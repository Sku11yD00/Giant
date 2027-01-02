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
    uint day_begins;  // the light outside jumped this frame: the sky's table still holds the light before
    uint gathers;     // cs_gather: a word a group (`count` of them: gather_groups)
    uint gathers_offset;
    uint gathered;    // write descriptor: what it found, a light word a face, the jobs' bricks one after another
};
ConstantBuffer<LightPush> push : register(b0);

// Where a face's own light is kept (own_light, below): a byte, at the end of the light pool's buffer, the
// first brick's last.
uint own_light_at(RWByteAddressBuffer light, uint slot) {
    uint bytes;
    light.GetDimensions(bytes);
    return bytes - (slot / k_light_slots + 1u) * k_light_slots + slot % k_light_slots;
}

// The day a brick was last lit by (day_word): a word a brick, before those bytes, the first brick's last.
uint brick_day_at(RWByteAddressBuffer light, uint index) {
    uint bytes;
    light.GetDimensions(bytes);
    const uint bricks = bytes / (5u * k_light_slots + 4u); // (Renderer::ensure_voxel_light)
    return bytes - bricks * k_light_slots - (index + 1u) * 4u;
}
static const uint k_no_day = 0xffffffffu;

// One group row per brick: 2 groups of 64 threads, 4 words each.
[shader("compute")]
[numthreads(64, 1, 1)]
void cs_clear(uint3 id : SV_DispatchThreadID) {
    if (id.y >= push.count || id.x * 4 >= k_brick_voxels) {
        return;
    }
    const uint index = read_buffer(push.jobs).Load(push.jobs_offset + id.y * 4);
    if (id.x == 0) {
        write_buffer(push.light).Store(brick_day_at(write_buffer(push.light), index), k_no_day);
    }
    // (Both slots: the voxels' and the thin ones' back faces'.)
    for (uint back = 0; back < 2; ++back) {
        const uint slot = light_slot(index, id.x * 4, back != 0u);
        write_buffer(push.light).Store4(slot * 4, uint4(0, 0, 0, 0));
        // (As bright as shown: a brick lit beside it in the same pass may see its new word and not yet its new byte.)
        write_buffer(push.light).Store(own_light_at(write_buffer(push.light), slot), 0x80808080u);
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

// What a glowing surface's light (src/glow_lights.h) says a voxel sends out by itself: its brightness where the
// voxel lies on it, as much as it covers of the voxel. None: it is not of it.
float3 own_glow(LocalLight lamp, float3 centre, float3 n, float size) {
    const float3 from = centre - lamp.position;
    float area;
    if (light_is_rect(lamp)) {
        const float3 up = cross(lamp.right, lamp.direction);
        if (dot(n, lamp.direction) < 0.5 || abs(dot(from, lamp.direction)) > 0.8 * size + 0.05 ||
            abs(dot(from, lamp.right)) > lamp.half_width + 0.5 * size || abs(dot(from, up)) > lamp.half_height + 0.5 * size) {
            return float3(0.0, 0.0, 0.0);
        }
        area = 4.0 * lamp.half_width * lamp.half_height;
    } else {
        if (length(from) > 1.2 * max(lamp.source_radius, 0.5 * size)) {
            return float3(0.0, 0.0, 0.0);
        }
        area = k_gi_pi * lamp.source_radius * lamp.source_radius; // (what is seen of it)
    }
    const float3 bright = lamp.color / max(max(area, size * size), 1e-6);
    return bright * min(1.0, 60.0 / max(bright.x, max(bright.y, max(bright.z, 1e-6)))); // (a word's most, its colour kept)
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
// Each face's light (a light word): first its own gather, then what each time of averaging made of it
// (surface_average), from one half to the other and back.
groupshared uint g_gathered[2 * k_light_slots];
// The brick's own voxels (which are filled, and their packed words) and the pool indices of the 27 bricks round it
// (next_bit; k_unbuilt: none to read), kept at hand: the averaging looks at some 40 voxels a face, four times over.
groupshared uint g_full[k_brick_voxels / 32u];
groupshared uint g_packed[k_brick_voxels];
groupshared uint g_next_held[27];
uint next_bit(int3 over) { return uint(over.x + 1 + 3 * (over.y + 1 + 3 * (over.z + 1))); }
groupshared float g_body_sun[k_max_voxel_bodies]; // per listed body: whether the sun reaches it

// The axis `n` points along most.
uint largest_axis(float3 n) {
    const float3 size = abs(n);
    return size.x > size.y ? (size.x > size.z ? 0u : 2u) : (size.y > size.z ? 1u : 2u);
}

// How a voxel's cones are turned: by its place along the surface (`n`: the face's normal; the two axes
// surface_average walks), stepping by odd shares of a turn. It stays the same from round to round (the light
// would shimmer), never repeats, and neighbours' turns lie evenly between each other's, so that averaged the
// cones look every way with few gaps and few doubles: turned by chance, they left walls lit through small
// windows as blotched as if there were half as many. (The steps: the best of some thousand in a model of a
// room with windows and sun patches; in 2^32 parts, so that they are exact however far out.)
static const uint2 k_turn_u = uint2(2976841833u, 1850701409u);
static const uint2 k_turn_v = uint2(3329458649u, 3505552307u);
float2 cone_turn(int3 voxel, float3 n) {
    const uint axis = largest_axis(n);
    const uint2 turn = uint(voxel[(axis + 1u) % 3u]) * k_turn_u + uint(voxel[(axis + 2u) % 3u]) * k_turn_v;
    return float2(turn >> 8u) / 16777216.0;
}

// The voxel at `v` (0 to 7 in the brick being lit, whose pool index is `index`; up to 8 past it a neighbour
// brick's): its brick's pool index, its place in it and its packed word. False: empty, not built or out of the
// window.
bool surface_voxel(ByteAddressBuffer pool, uint index, int3 v, out uint held, out uint at, out uint packed) {
    const int3 over = v >> 3;
    const int3 local = v & 7;
    held = index;
    at = uint(local.x + 8 * (local.y + 8 * local.z));
    packed = 0u;
    if (all(over == int3(0, 0, 0))) {
        packed = g_packed[at];
        return ((g_full[at >> 5] >> (at & 31u)) & 1u) != 0u;
    }
    held = g_next_held[next_bit(over)];
    if (held >= k_unbuilt || ((pool.Load(held * k_brick_bytes + (at >> 5) * 4) >> (at & 31u)) & 1u) == 0u) {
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
bool surface_covered(ByteAddressBuffer pool, uint index, int3 v, int3 out_step, float3 n) {
    uint held;
    uint at;
    uint packed;
    return surface_voxel(pool, index, v + out_step, held, at, packed) && same_surface(face_normal(packed, n), n) <= 0.0;
}

// A face's light as its brick alone made it, before the bricks next door had their part (surface_average): what
// they in turn are given, so that light goes one brick over and no farther, and old light is gone a round later.
// Kept as its brightness over the face's light word's, a byte a face in thirty-seconds of a stop (own_light_at;
// Renderer::ensure_voxel_light makes the room). Its colour is the word's, so an old tint takes a few rounds more.
float3 own_light(RWByteAddressBuffer light, uint slot, uint word) {
    const uint at = own_light_at(light, slot);
    const uint part = (light.Load(at & ~3u) >> ((at & 3u) * 8u)) & 255u;
    return unpack_light(word) * exp2((float(part) - 128.0) / 32.0);
}
void store_own_light(RWByteAddressBuffer light, uint slot, float3 own, float3 shown) {
    const float3 y = float3(0.2126, 0.7152, 0.0722);
    const float stops = log2((dot(own, y) + 1e-6) / (dot(shown, y) + 1e-6));
    const uint part = uint(clamp(round(stops * 32.0) + 128.0, 0.0, 255.0));
    const uint at = own_light_at(light, slot);
    const uint shift = (at & 3u) * 8u;
    // (Its three neighbours in the word are other threads'; this byte is this one's alone: turned over in one go.)
    const uint before = (light.Load(at & ~3u) >> shift) & 255u;
    light.InterlockedXor(at & ~3u, (before ^ part) << shift);
}

// The light outside in a word: its brightness and the sky's own, in eighths of a stop, and the sun's way.
uint day_word(Frame f) {
    const float3 y = float3(0.2126, 0.7152, 0.0722);
    const float3 sun = f.sun_direction.xyz;
    const float sky = dot(max(f.sky_light.rgb, float3(0.0, 0.0, 0.0)), y);
    const float all = dot(max(f.sun_light.rgb, float3(0.0, 0.0, 0.0)), y) * max(sun.y, 0.0) + sky;
    const float2 stops = clamp(round(log2(float2(all, sky) + 1e-6) * 8.0) + 160.0, 0.0, 254.0);
    const uint2 way = uint2(round(clamp(sun.xz, -1.0, 1.0) * 127.0) + 127.0);
    return uint(stops.x) | (uint(stops.y) << 8) | (way.x << 16) | (way.y << 24);
}
// Whether a brick lit by the day `a` is as one lit by `b`: brighter or darker by k_beyond at most, the sky too where
// it is a good part of it, and the sun not 5 degrees or so round where it is most of it. (A day running at its own
// pace changes less in a round.)
bool same_day(uint a, uint b) {
    if (a == b) {
        return true;
    }
    const int4 one = int4(int(a & 255u), int((a >> 8) & 255u), int((a >> 16) & 255u), int(a >> 24));
    const int4 two = int4(int(b & 255u), int((b >> 8) & 255u), int((b >> 16) & 255u), int(b >> 24));
    const int4 off = abs(one - two);
    const bool sky = max(one.y, two.y) > max(one.x, two.x) - 24; // (an eighth)
    const bool sun = min(one.x - one.y, two.x - two.y) > 8;      // (half of it or more)
    return off.x <= 5 && (!sky || off.y <= 5) && (!sun || max(off.z, off.w) <= 11);
}

// The light of the voxel at `v`, its face looking the way of `n`, and how much it is of the same surface (0:
// empty, not lit yet, covered or facing elsewhere). In the brick what this round has so far (`half_from`: where
// its half of g_gathered starts); next door what that brick alone made of it the last round.
float surface_mate(RWByteAddressBuffer light, ByteAddressBuffer pool, uint index, int3 v,
                   int3 out_step, float3 n, uint half_from, out float3 lit) {
    lit = float3(0.0, 0.0, 0.0);
    uint held;
    uint at;
    uint packed;
    if (!surface_voxel(pool, index, v, held, at, packed)) {
        return 0.0;
    }
    const float same = same_surface(face_normal(packed, n), n);
    if (same <= 0.0 || surface_covered(pool, index, v, out_step, n)) {
        return 0.0;
    }
    const uint slot = face_slot(held, at, packed, n);
    const uint word = held == index ? g_gathered[half_from + slot - held * k_light_slots] : light.Load(slot * 4);
    lit = held == index ? unpack_light(word) : own_light(light, slot, word);
    return light_lit(word) ? same : 0.0;
}

// A face's gather averaged with those round it on the same surface, two voxels each way (a tent):
// each looks along its own five cones, so 25 together see as with many more, for the price of
// five. The surface is followed where it slopes; past an edge or under a wall it ends. A covered
// face (surface_covered) takes only its neighbours', the darker ones more: between a room's floor and
// the street's under the wall, the light must not come in.
static const int k_mates = 2;
static const float k_beyond = 1.5;
// ...and that so many times over, in place (loads, no more cones): after one time the 25 lots of cones still
// differ from place to place, and a room lit through small windows, or a house's dark side by a street lamp,
// had its plain walls and ceilings blotched a metre across for good (the owner's machine, 2026-12-29). First
// the brick by itself; then with the bricks next door (`next_door`), each as it was by itself (own_light): that
// evens out blotches as wide as a brick. (Given their light as shown, which holds this brick's of the round
// before, old light went to and fro: noon turned to midnight left a bright grid for over a second.)
static const uint k_average_alone = 2;
groupshared uint g_next_today; // of the 27 bricks round this one: which were last lit by this frame's day (next_bit)
static const uint k_average_times = 4;
float3 surface_average(RWByteAddressBuffer light, ByteAddressBuffer pool, uint index, int3 v,
                       float3 n, uint half_from, bool next_door, uint own, float changed) {
    const uint axis = largest_axis(n);
    const uint ua = (axis + 1u) % 3u;
    const uint va = (axis + 2u) % 3u;
    const float rise_u = -n[ua] / n[axis];
    const float rise_v = -n[va] / n[axis];
    int3 out_step = int3(0, 0, 0);
    out_step[axis] = n[axis] > 0.0 ? 1 : -1;
    const bool covered = surface_covered(pool, index, v, out_step, n);
    float weight = covered ? 0.0 : float((k_mates + 1) * (k_mates + 1));
    float3 sum = unpack_light(own) * weight;
    // Those next door hold what they had a round ago. In still light that is what they have: they count as they are.
    // Where this face's own light `changed` since (a sign that blinks, a lamp put out), theirs may have too or not yet:
    // of what they hold, and that as many times over, and all between, what is nearest this face's own. (As held, a
    // wall of blinking signs had a grid of the light of a moment before along its bricks' edges.)
    // Those that were not lit by the same day (g_next_today) hold the light of before noon turned to midnight, for a
    // frame or, out of the reach lit first, for seconds: of them also no more than k_beyond times the most of this
    // brick's own light here, nor less than that part of the least. So no grid of the old day shows along the bricks' edges. (All held so,
    // a wall lit from one side had a straight edge where two bricks meet.) A covered face has no light of its own to
    // tell by: the darker, and no more than that part of the most, where its brick has any of the surface.
    float3 beyond = float3(0.0, 0.0, 0.0);
    float beyond_weight = 0.0;
    float3 today = float3(0.0, 0.0, 0.0);
    float today_weight = 0.0;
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
                const int3 over = at >> 3;
                if (!next_door && any(over != int3(0, 0, 0))) {
                    continue;
                }
                float3 lit;
                const float same = surface_mate(light, pool, index, at, out_step, n, half_from, lit);
                if (same > 0.0) {
                    near |= inner ? 1u << bit : 0u;
                    float share = same * float((k_mates + 1 - abs(i)) * (k_mates + 1 - abs(j)));
                    if (covered) {
                        share /= dot(lit, float3(0.2126, 0.7152, 0.0722)) + 1e-3;
                    }
                    if (all(over == int3(0, 0, 0))) {
                        sum += share * lit;
                        weight += share;
                        low = min(low, lit);
                        high = max(high, lit);
                        ++fresh;
                    } else if (((g_next_today >> next_bit(over)) & 1u) != 0u) {
                        today += share * lit;
                        today_weight += share;
                    } else {
                        beyond += share * lit;
                        beyond_weight += share;
                    }
                }
            }
        }
    }
    const float3 mine = covered ? float3(0.0, 0.0, 0.0) : unpack_light(own);
    if (today_weight > 0.0) {
        const float3 held = today / today_weight;
        // (A covered face has no light of its own to tell by: as held.)
        sum += (covered ? held : clamp(mine, held * min(changed, 1.0), held * max(changed, 1.0))) * today_weight;
        weight += today_weight;
    }
    if (beyond_weight > 0.0) {
        const float3 held = beyond / beyond_weight;
        float3 mean = clamp(mine, held * min(changed, 1.0), held * max(changed, 1.0));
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

// A brick is lit in two passes. cs_gather finds the light reaching each of its faces (a filled voxel's; a thin
// voxel's two): five cones, a ray at the sun, its lamps', each a march through the world. cs_light then averages
// each with its neighbours' and keeps them.
//
// The GPU lights its bricks side by side, so the pass takes as long as its slowest thread, however few bricks are
// lit. One group a brick traced a face's or two's (a wood's) six marches and its lamps' one after another: 1.4 to
// 2.1 ms on an RTX 5090 that no brick left out would have saved, while most of it stood idle. So a brick takes as
// many groups as it has faces for (gather_groups, src/voxel_light.h), and the threads of one share the marches out, a
// cone each, two at most; neighbours' same cones in a wave, as they run alike.
//
// gather_groups' word for a group: its job << 9 | the brick's first 32 voxels of its own (as 32s) << 5 | how many 32s.
static const uint k_gather_threads = 128;
static const uint k_gather_faces = 64;        // most a group has (32 thin voxels': gather_groups)
static const uint k_gather_rays = k_cones + 1u; // a face's: its cones, then the sun's
groupshared uint g_faces[k_gather_faces];     // voxel, + 512 for a thin voxel's back face
groupshared uint g_face_count;
groupshared float2 g_face_under[k_gather_faces]; // g_under, g_buried
groupshared float4 g_cones[k_gather_faces * k_cones]; // what came along it; a: its g_cone_leaves
groupshared uint g_sunny[k_gather_faces];
groupshared float3 g_wood[k_gather_faces];       // wood_light
groupshared float3 g_lamp_part[3u * k_gather_threads]; // a thread's share of a face's lamps: the lamps', what glows', its own

// A face to light, as every step of cs_gather needs it.
struct GatherFace {
    uint at; // its voxel in the brick
    bool back;
    float3 centre;
    float3 n;
    float3 origin; // out of its own voxel, along the normal
};
GatherFace gather_face(ByteAddressBuffer pool, uint index, uint filled, float3 brick_min, float size) {
    GatherFace face;
    face.at = filled & (k_brick_voxels - 1u);
    face.back = filled >= k_brick_voxels;
    const float3 n = unpack_normal(pool.Load(index * k_brick_bytes + 64 + face.at * 4));
    face.n = face.back ? -n : n;
    face.centre = brick_min + (float3(float(face.at & 7u), float((face.at >> 3) & 7u), float(face.at >> 6)) + 0.5) * size;
    face.origin = face.centre + face.n * size;
    return face;
}

[shader("compute")]
[numthreads(128, 1, 1)]
void cs_gather(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    if (group.x >= push.count) {
        return;
    }
    g_smooth_cones = push.smooth_cones != 0u;
    g_land.buffer = push.land;
    g_land.offset = push.land_offset;
    g_land.corner = float2(push.land_x, push.land_z);
    g_land.on = push.land_on != 0u;
    const uint part = read_buffer(push.gathers).Load(push.gathers_offset + group.x * 4);
    const uint job = part >> 9;
    const uint voxels_from = ((part >> 5) & 15u) * 32u;
    const uint voxels = (part & 31u) * 32u;
    ByteAddressBuffer jobs = read_buffer(push.jobs);
    const uint at = push.jobs_offset + job * 48;
    const uint4 head = jobs.Load4(at);
    const int3 brick = asint(jobs.Load4(at + 16)).xyz;
    const float4 over = asfloat(jobs.Load4(at + 32));
    const uint index = head.x;
    const uint level = head.y & 0x7fffffffu; // (its top bit: holes in the land over it, gpu_layout.h)
    ByteAddressBuffer pool = read_buffer(push.pool);
    RWByteAddressBuffer light = write_buffer(push.light);

    if (lane == 0) {
        g_face_count = 0;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint v = voxels_from + lane; v < voxels_from + voxels; v += k_gather_threads) {
        const bool full = ((pool.Load(index * k_brick_bytes + (v >> 5) * 4) >> (v & 31u)) & 1u) != 0u;
        // (One add a wave, the wave's in order.)
        const uint faces = full ? (thin_voxel(pool.Load(index * k_brick_bytes + 64 + v * 4)) ? 2u : 1u) : 0u;
        const uint wave_faces = WaveActiveSum(faces);
        uint first = 0;
        if (WaveIsFirstLane() && wave_faces > 0u) {
            InterlockedAdd(g_face_count, wave_faces, first);
        }
        first = WaveReadLaneFirst(first) + WavePrefixSum(faces);
        for (uint b = 0; b < faces && first + b < k_gather_faces; ++b) {
            g_faces[first + b] = v + b * k_brick_voxels;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    const uint count = min(g_face_count, k_gather_faces);

    const Frame f = load_frame(push.frame, push.frame_offset);
    VoxelWorld w;
    w.pool = push.pool;
    w.table = push.table;
    w.levels = push.levels;
    w.levels_offset = push.levels_offset;
    w.level_count = push.level_count;
    w.bricks_per_axis = push.bricks_per_axis;
    w.stand_ins = fallen_leaves(f.bare.x); // everything casts and bounces, but leaves that have fallen
    w.lamps = push.lamps;
    w.lamps_on = push.lamps_on;
    const Level l = load_level(read_buffer(push.levels), push.levels_offset, level);
    const float3 brick_min = l.origin + float3(brick - l.brick) * l.brick_size;
    const float size = l.brick_size / 8.0;
    const float3 sun_dir = f.sun_direction.xyz;
    const bool sun_up = dot(sun_dir, sun_dir) > 0.5;
    // Its bodies: whether the sun reaches each (one march a body a group:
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
    if (lane < count) {
        const GatherFace face = gather_face(pool, index, g_faces[lane], brick_min, size);
        // How far under the land it starts: from a voxel's depth on (a wall's foot at the ground's level is
        // not), at two all of it (LightJob::ground: the land's
        // height over the brick's corners).
        const float2 across = saturate((face.origin.xz - brick_min.xz) / l.brick_size);
        const float land = lerp(lerp(over.x, over.y, across.x), lerp(over.z, over.w, across.x), across.y);
        const float in_ground = buried(face.centre, size, land - (face.centre.y + 0.5 * size - brick_min.y), (head.y >> 31) != 0u);
        g_face_under[lane] = float2(max(saturate((land - (face.origin.y - brick_min.y)) / size - 1.0), in_ground), in_ground);
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint j = lane; j < count * k_gather_rays; j += k_gather_threads) {
        const uint at_face = j % count;
        const uint k = j / count;
        const GatherFace face = gather_face(pool, index, g_faces[at_face], brick_min, size);
        g_under = g_face_under[at_face].x;
        g_buried = g_face_under[at_face].y;
        if (k < k_cones) {
            const int3 in_brick = int3(int(face.at & 7u), int((face.at >> 3) & 7u), int(face.at >> 6));
            const float3 dir = cone_way(face.n, cone_turn(brick * 8 + in_brick, face.n), k);
            const float3 came = trace_cone(w, light, f, face.origin, dir, float4(face.n, dot(face.n, face.centre + face.n * size)), level, size);
            g_cones[at_face * k_cones + k] = float4(came, g_cone_leaves);
            continue;
        }
        bool sun = false;
        if (sun_up && dot(face.n, sun_dir) > 0.0) {
            bool body_shade = false;
            for (uint q = 0; q < body_count && !body_shade; ++q) {
                body_shade = body_blocks(load_body(bodies, push.bodies_offset + bodies.Load(push.body_entries_offset + (body_first + q) * 4) *
                                                               k_voxel_body_bytes),
                                         face.origin, sun_dir);
            }
            if (!body_shade) {
                float hit_t;
                uint hit;
                uint hit_at;
                // The voxel's own surface is left out: a plane a voxel above its
                // centre, as a surface on a voxel boundary fills a voxel on each
                // side, and the inner one's must not shade it.
                sun = !march_voxels_from(w, face.origin, sun_dir, level, size * 0.5, 3.0e38, float4(0.0, 0.0, 0.0, -1.0),
                                         float4(face.n, dot(face.n, face.centre) + size), hit_t, hit, hit_at);
            }
        }
        g_sunny[at_face] = sun ? 1u : 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    // Its lamps, a face's shared out among as many threads as there are for it (two or more); the last of them also
    // looks for the day through closed crowns.
    const uint shares = count > 0u ? k_gather_threads / count : 1u;
    const uint share = count > 0u ? lane / count : shares;
    if (share < shares) {
        const uint at_face = lane % count;
        const GatherFace face = gather_face(pool, index, g_faces[at_face], brick_min, size);
        g_under = g_face_under[at_face].x;
        g_buried = g_face_under[at_face].y;
        if (share == shares - 1u) {
            const float2 turn = cone_turn(brick * 8 + int3(int(face.at & 7u), int((face.at >> 3) & 7u), int(face.at >> 6)), face.n);
            float leaves = 0.0; // what the cones met of trees' voxels above, and the one that met the most
            float most = 0.0;
            float3 up = float3(0.0, 1.0, 0.0);
            for (uint k = 0; k < k_cones; ++k) {
                const float met = g_cones[at_face * k_cones + k].w;
                const float3 dir = cone_way(face.n, turn, k);
                if (dir.y > 0.1) {
                    leaves += met;
                    if (met * dir.y > most) {
                        most = met * dir.y;
                        up = dir;
                    }
                }
            }
            g_wood[at_face] = wood_light(w, f, face.origin, float4(face.n, dot(face.n, face.centre + face.n * size)), level, leaves, up);
        }
        if (push.lamps_on != 0u) {
            float3 lamp = float3(0.0, 0.0, 0.0);
            float3 glow = float3(0.0, 0.0, 0.0);
            float3 own = float3(0.0, 0.0, 0.0);
            ByteAddressBuffer lamps = read_buffer(push.lamp_lights);
            for (uint k = share; k < head.w; k += shares) {
                const uint entry = lamps.Load(push.lamp_entries_offset + (head.z + k) * 4);
                const uint lamp_at = push.lamp_lights_offset + (entry & 0x7FFFFFFFu) * k_light_bytes;
                const LocalLight source = load_light(lamps, lamp_at);
                if (entry >= 0x80000000u) { // (gpu::k_lamp_entry_own: what it sends is in another's light)
                    own = max(own, own_glow(source, face.centre, face.n, size));
                    continue;
                }
                const float3 sent = lamp_on_voxel(w, source, face.centre, face.n, size, face.origin, level);
                // (A glowing surface's is no lamp's: what is near takes it from here, as bounce light.)
                const uint glows_as = lamps.Load(lamp_at + k_light_glow_at);
                if (glows_as != 0u) {
                    glow += sent;
                    if (glows_as == 2u) {
                        continue; // (several as one: on no surface, gpu::k_light_glows_together)
                    }
                    own = max(own, own_glow(source, face.centre, face.n, size));
                } else {
                    lamp += sent;
                }
            }
            g_lamp_part[lane * 3u] = lamp;
            g_lamp_part[lane * 3u + 1u] = glow;
            g_lamp_part[lane * 3u + 2u] = own;
        }
    }
    GroupMemoryBarrierWithGroupSync();
    if (lane < count) {
        const GatherFace face = gather_face(pool, index, g_faces[lane], brick_min, size);
        const float3 n = face.n;
        const float3 centre = face.centre;
        const float3 origin = face.origin;
        float3 bounce = g_wood[lane];
        for (uint k = 0; k < k_cones; ++k) {
            bounce += g_cones[lane * k_cones + k].rgb;
        }
        bounce /= float(k_cones);
        // Its bodies (see above).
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
        float3 glow = float3(0.0, 0.0, 0.0);
        if (push.lamps_on != 0u) {
            float3 lamp = float3(0.0, 0.0, 0.0);
            float3 own = float3(0.0, 0.0, 0.0);
            for (uint s = 0; s < shares; ++s) {
                const uint of = (s * count + lane) * 3u;
                lamp += g_lamp_part[of];
                glow += g_lamp_part[of + 1u];
                own = max(own, g_lamp_part[of + 2u]);
            }
            // (Its own light in the lamps' place only where that is what is seen of it: a floor that glows
            // faintly under a bright lamp still sends the lamp's light on.)
            const float own_most = max(own.x, max(own.y, own.z));
            const bool glows = own_most > 0.001 && own_most > 0.25 * max(lamp.x, max(lamp.y, lamp.z));
            write_buffer(push.lamps).Store(light_slot(index, face.at, face.back) * 4, pack_light(glows ? own : lamp, glows)); // (k_lamp_glows)
        }
        write_buffer(push.gathered).Store((job * k_light_slots + g_faces[lane]) * 4, pack_light(bounce + glow, g_sunny[lane] != 0u));
    }
}

// One group per brick, 256 threads: its faces are listed again (in order within each wave), and what cs_gather found
// for each is averaged with those round it.
static const uint k_light_threads = 256;

[shader("compute")]
[numthreads(256, 1, 1)]
void cs_light(uint3 group : SV_GroupID, uint lane : SV_GroupIndex) {
    if (group.x >= push.count) {
        return;
    }
    ByteAddressBuffer jobs = read_buffer(push.jobs);
    const uint at = push.jobs_offset + group.x * 48;
    const uint index = jobs.Load(at);
    const uint level = jobs.Load(at + 4) & 0x7fffffffu;
    const int3 brick = asint(jobs.Load4(at + 16)).xyz;
    ByteAddressBuffer pool = read_buffer(push.pool);
    RWByteAddressBuffer light = write_buffer(push.light);
    const uint base = index * k_brick_bytes;

    if (lane == 0) {
        g_count = 0;
        g_next_today = 0u;
    }
    GroupMemoryBarrierWithGroupSync();
    for (uint k = 0; k < k_brick_voxels / k_light_threads; ++k) {
        const uint v = lane + k * k_light_threads;
        const uint word = pool.Load(base + (v >> 5) * 4);
        const bool full = ((word >> (v & 31u)) & 1u) != 0u;
        const uint packed = full ? pool.Load(base + 64 + v * 4) : 0u;
        g_packed[v] = packed;
        if ((v & 31u) == 0u) {
            g_full[v >> 5] = word;
        }
        // Its faces (a thin voxel's two): one add a wave, the wave's in order.
        const uint faces = full ? (thin_voxel(packed) ? 2u : 1u) : 0u;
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
    const Level l = load_level(read_buffer(push.levels), push.levels_offset, level);
    const uint count = g_count;
    RWByteAddressBuffer gathered = write_buffer(push.gathered);
    for (uint j = lane; j < count; j += k_light_threads) {
        g_gathered[g_filled[j]] = gathered.Load((group.x * k_light_slots + g_filled[j]) * 4);
    }
    // Each face's own gather, averaged with its neighbours' (the brick's own are all here), and what that made
    // of them again.
    ByteAddressBuffer table = read_buffer(push.table);
    static_assert(k_average_times > k_average_alone && k_average_times <= k_average_alone + 2,
                  "what the brick alone made of it is kept in g_gathered for one more time only");
    const uint today = day_word(f);
    if (lane < 27u) {
        const int3 next = brick - l.brick + int3(int(lane % 3u), int((lane / 3u) % 3u), int(lane / 9u)) - 1;
        const int bricks = int(push.bricks_per_axis);
        uint held = k_unbuilt;
        if (all(next >= int3(0, 0, 0)) && all(next < int3(bricks, bricks, bricks))) {
            held = table.Load((level * uint(bricks * bricks * bricks) + slot_of(l.brick + next, bricks)) * 4);
            if (held < k_unbuilt && same_day(light.Load(brick_day_at(light, held)), today)) {
                InterlockedOr(g_next_today, 1u << lane);
            }
        }
        g_next_held[lane] = held;
    }
    [unroll]
    for (uint r = 0; r < k_average_times; ++r) {
        GroupMemoryBarrierWithGroupSync();
        const uint half_from = (r & 1u) * k_light_slots;
        const uint half_to = k_light_slots - half_from;
        for (uint m = lane; m < count; m += k_light_threads) {
            const uint i = g_filled[m] & (k_brick_voxels - 1u);
            const bool back = g_filled[m] >= k_brick_voxels;
            const uint packed = g_packed[i];
            const float3 n = back ? -unpack_normal(packed) : unpack_normal(packed);
            const uint own = g_gathered[half_from + g_filled[m]];
            float changed = 1.0;
            if (r >= k_average_alone) {
                // What the brick alone made of it, now over a round ago.
                const uint slot = light_slot(index, i, back);
                const uint word = light.Load(slot * 4);
                if (light_lit(word)) {
                    const float3 y = float3(0.2126, 0.7152, 0.0722);
                    changed = (dot(unpack_light(g_gathered[(k_average_alone & 1u) * k_light_slots + g_filled[m]]), y) + 1e-5) /
                              (dot(own_light(light, slot, word), y) + 1e-5);
                    // (At the byte's ends what it was is not known, only that it was darker or brighter still: in still
                    // light a face 4 stops under its neighbours would come and go.)
                    const uint at = own_light_at(light, slot);
                    const uint part = (light.Load(at & ~3u) >> ((at & 3u) * 8u)) & 255u;
                    changed = part == 0u ? max(changed, 1.0) : part == 255u ? min(changed, 1.0) : changed;
                }
            }
            const float3 bounce = surface_average(light, pool, index, int3(int(i & 7u), int((i >> 3) & 7u), int(i >> 6)), n,
                                                  half_from, r >= k_average_alone, own, changed);
            const uint word = pack_light(bounce, (own & 0x80000000u) != 0u);
            if (r + 1u < k_average_times) {
                g_gathered[half_to + g_filled[m]] = word;
            } else {
                const uint slot = light_slot(index, i, back);
                // (What the brick alone made of it is still in its half: of the times since, the last does not write there.)
                store_own_light(light, slot, unpack_light(g_gathered[(k_average_alone & 1u) * k_light_slots + g_filled[m]]),
                                unpack_light(word));
                light.Store(slot * 4, word);
            }
        }
    }
    // (After its faces. One lit in the very frame the light jumped has the sky of the frame before: no day's.)
    AllMemoryBarrierWithGroupSync();
    if (lane == 0) {
        light.Store(brick_day_at(light, index), push.day_begins != 0u ? k_no_day : today);
    }
}
