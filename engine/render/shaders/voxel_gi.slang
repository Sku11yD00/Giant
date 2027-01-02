// Global illumination from the lit voxel world (src/voxel_light.h).
//
// Every filled voxel has a light word in the light pool (two u32 slots per
// voxel, brick after brick, beside the brick pool: light_slot): the bounce
// and sky light reaching it, and whether the sun does; a thin voxel one for
// each of its two faces. voxel_light.slang fills them a
// budgeted number of bricks a frame, by tracing cones from each voxel
// through the clipmap (its coarser levels serve as the cones' wider
// samples); what the cones meet is lit from those same words, so light
// bounces once more each time a brick is lit again.
//
// Shading then looks the light up at each pixel (voxel_bounce): no rays,
// no noise and nothing carried over from earlier frames, so the picture is
// as sharp moving as standing still.
//
// Light words: 9-bit R, G, B mantissas over a shared 4-bit exponent (1-15:
// m / 512 * 2^(e - 9); 0: not lit yet), then the sun bit (voxel::pack_light).
#pragma once
#include "land_map.slang"
#include "season_color.slang"
#include "voxel_march.slang"

static const uint k_brick_voxels = 512;
// Light words a brick (and lamp words: the lamp pool is laid out alike): its voxels' first, then its
// thin voxels' back faces' (the face the other way from its axis), at the same voxel + 512.
static const uint k_light_slots = 2 * k_brick_voxels;
uint light_slot(uint index, uint voxel, bool back) { return index * k_light_slots + voxel + (back ? k_brick_voxels : 0u); }
// The slot of the face of voxel `voxel` (packed `packed`) of brick `index` turned towards `toward`
// (any voxel but a thin one: its only word).
uint face_slot(uint index, uint voxel, uint packed, float3 toward) {
    return light_slot(index, voxel, thin_voxel(packed) && dot(thin_axis(packed), toward) < 0.0);
}
// That face's normal (any voxel but a thin one: its normal).
float3 face_normal(uint packed, float3 toward) {
    const float3 n = unpack_normal(packed);
    return thin_voxel(packed) && dot(n, toward) < 0.0 ? -n : n;
}
// The same for a march's hit (`hit_at`: pool index * 512 + voxel).
uint hit_slot(uint hit_at, uint packed, float3 toward) { return face_slot(hit_at >> 9, hit_at & 511u, packed, toward); }

// What a voxel sends back (voxel_seen, with its glow), worked out once when its brick is lit, for reflections,
// which else read and work out three words for each of the eight voxels round every sample. Kept in the voxel's
// second slot, its back face's, which only a thin voxel has: a word with no exponent where a light word has its
// own (so "not lit" to whoever took it for one), but RGB in 8 bits each and another exponent e in bits 24 to 26
// and 31 (m / 256 * 2^(e - 12)). 0: not stored (not lit since it was built, darker or brighter than it holds, or
// by more than the voxel: water by the way it is looked at, a thin voxel by its face, a far wood and leaves by
// how full and how bare they are): worked out as it was. k_seen_empty: nothing there.
static const uint k_seen_empty = 1u;
static const uint k_seen_exponent = 0x87000000u;
static const float k_seen_least = 1.0 / 16384.0; // (32 steps at the lowest exponent)
static const float k_seen_most = 7.98;
static const uint k_clear_seen = 0x80000000u; // in cs_clear's list: a brick built again in place, only these words of it
bool seen_word(uint w) { return ((w >> 27) & 15u) == 0u && (w & k_seen_exponent) != 0u; }
uint pack_seen(float3 c) {
    const float3 v = max(c, float3(0.0, 0.0, 0.0));
    const float peak = max(v.x, max(v.y, v.z));
    if (!(peak >= k_seen_least && peak < k_seen_most)) {
        return 0u; // (and NaN)
    }
    uint e = 1u;
    [loop]
    while (e < 15u && peak >= 255.5 / 256.0 * exp2(float(e) - 12.0)) {
        ++e;
    }
    const uint3 m = min(uint3(floor(v * (256.0 / exp2(float(e) - 12.0)) + 0.5)), uint3(255u, 255u, 255u));
    return m.x | (m.y << 8) | (m.z << 16) | ((e & 7u) << 24) | ((e >> 3) << 31);
}
float3 unpack_seen(uint w) {
    const uint e = ((w >> 24) & 7u) | ((w >> 31) << 3);
    return float3(float(w & 255u), float((w >> 8) & 255u), float((w >> 16) & 255u)) * (exp2(float(e) - 12.0) / 256.0);
}
bool seen_stored(uint packed) {
    return !thin_voxel(packed) && !water_voxel(packed) && !cut_voxel(packed) && voxel_turn(packed) != k_turn_leaves;
}

bool light_lit(uint w) { return ((w >> 27) & 15u) != 0u; }
bool light_sun(uint w) { return (w >> 31) != 0u; }

float3 unpack_light(uint w) {
    const uint e = (w >> 27) & 15u;
    if (e == 0u) {
        return float3(0.0, 0.0, 0.0);
    }
    const float scale = exp2(float(e) - 9.0) / 512.0;
    return float3(float(w & 511u), float((w >> 9) & 511u), float((w >> 18) & 511u)) * scale;
}

uint pack_light(float3 c, bool sun) {
    const float3 v = clamp(c, float3(0.0, 0.0, 0.0), float3(63.875, 63.875, 63.875)); // NaN: 0 (clamp's max(0, NaN))
    const float peak = max(v.x, max(v.y, v.z));
    uint e = 1u;
    [loop]
    while (e < 15u && peak >= exp2(float(e) - 9.0)) {
        ++e;
    }
    float scale = 512.0 / exp2(float(e) - 9.0);
    if (uint(floor(peak * scale + 0.5)) > 511u && e < 15u) {
        ++e;
        scale *= 0.5;
    }
    const uint3 m = min(uint3(floor(v * scale + 0.5)), uint3(511u, 511u, 511u)); // halves up, as std::lround
    return m.x | (m.y << 9) | (m.z << 18) | (e << 27) | (sun ? 0x80000000u : 0u);
}

// The light from the sky along a direction: the ambient light (common.slang).
float3 sky_radiance(Frame f, float3 dir) {
    return ambient_light(f, dir);
}

static const float k_gi_pi = 3.14159265;

// The light lamps give a voxel (src/voxel_lamps.h; its lamp word, beside
// its light word: `slot` its light_slot), over pi as the light
// word holds it. Kept apart from the light word: what the voxel sends on,
// not what pixels near it take again (the lamps light those themselves).
// A voxel of something that glows holds its own light here instead (the top
// bit: k_lamp_glows), for what sees it: reflections, the far field. Not for
// the bounce light's cones: src/glow_lights.h's lights bring that, evenly,
// where a few cones would find a small bright thing by chance.
static const uint k_lamp_glows = 0x80000000u;
uint voxel_lamp_word(VoxelWorld w, uint slot) {
    return w.lamps_on != 0u ? write_buffer(w.lamps).Load(slot * 4) : 0u; // (else the descriptor is no lamp words: never loaded)
}
float3 lamp_light(uint word) { return (word & k_lamp_glows) == 0u ? unpack_light(word) : float3(0.0, 0.0, 0.0); }
float3 lamp_glow(uint word) { return (word & k_lamp_glows) != 0u ? unpack_light(word) : float3(0.0, 0.0, 0.0); }
static uint g_lamp_word = 0u; // what voxel_lamp read last: its glow is lamp_glow(g_lamp_word)
float3 voxel_lamp(VoxelWorld w, uint slot) {
    g_lamp_word = voxel_lamp_word(w, slot);
    return lamp_light(g_lamp_word);
}

// Snow lying on a voxel (Frame::snow): how much of its face `n` it whitens, `centre` and `size` its own
// (camera-relative). Faces that look up, in the open: with nothing over them in the weather's cover map
// (a metre a texel, 128 m round the camera; past it all is open), by more than the voxel's own height,
// so a floor under a roof stays as it is. What is looked at from under cover, and has something as high over it, is under
// the same roof as far as is known, and has none: a coarse voxel as tall as a room, floor and roof in one; the
// voxels where a wall meets the roof, which face between the two, 45 degrees up (a long hall's depth was a sixth
// lighter with snow on its roof). Under cover: something over the way there (from `origin` along `dir`), a metre
// on or halfway: an outer wall's cone is out from under its own roof's texel by then, and one going up a slope is over
// the ground. What stands well above that cover keeps its snow, a hillside seen from a porch; what of it is lower loses it.
// (The weather is the camera's: a weather zone's edge is not looked for. Water and its ice stay water.)
static const float3 k_snow_bounce = float3(0.82, 0.85, 0.9);
static const uint k_snow_map = 256u; // texels a side, a metre each (sky_common.slang k_cover_size)
// The map's height (camera-relative) over a place; far under everything past its square.
float snow_map(Frame f, float2 at) {
    const int2 t = int2(floor(at - f.snow_corner.xy));
    return all(t >= int2(0, 0)) && all(t < int2(int(k_snow_map), int(k_snow_map)))
               ? read_texture_float(asuint(f.snow.y)).Load(int3(t, 0)) + f.snow.z
               : -1.0e9;
}
static const float k_snow_under = 0.25; // metres of something over a place before it is under it
static const float k_snow_beyond = 2.0; // higher than that cover by this: another thing
float snowed_at(Frame f, float3 n, float3 centre, float size, float3 origin, float3 dir) {
    const float up = f.snow.x > 0.0 ? smoothstep(0.35, 0.8, n.y) : 0.0;
    if (up <= 0.0) {
        return 0.0;
    }
    const float top = snow_map(f, centre.xz);
    if (top > centre.y + 0.5 * size + 1.0) {
        return 0.0;
    }
    [branch] if (top > origin.y + k_snow_under) { // (most of it lies lower than that: no more asked of the map)
        const float3 on = origin + dir * min(1.0, 0.5 * length(centre - origin));
        const float cover = snow_map(f, on.xz);
        if (cover > on.y + k_snow_under && top < cover + k_snow_beyond) {
            return 0.0;
        }
    }
    return f.snow.x * up;
}
// The snow on the voxel voxel_radiance is asked about: set by who knows where that is.
static float g_snowed = 0.0;

// What a filled voxel sends back (diffuse, the same every way), as shading
// lights a Lambert surface: its colour times the sun over pi (if it
// reaches it) plus the light reaching it (ambient-like, as the flat sky
// colours are) and the lamps'. Not lit yet: the sky colours stand in.
// `n`: the face's normal (a thin voxel's: the face its light word is of).
float3 voxel_radiance(Frame f, uint packed, float3 n, uint light, float3 lamp) {
    float3 albedo = unpack_color(packed);
    // (Leaves as the year has turned them, all by a middling tone: what they send on, not what is seen.)
    if (f.season.x > 0.0 && turning_voxel(packed)) {
        albedo = season_color(albedo, f.season.xy, 0.4, 0.5, voxel_turn(packed) == k_turn_grass);
    }
    if (g_snowed > 0.0 && !water_voxel(packed)) {
        albedo = lerp(albedo, k_snow_bounce, cut_voxel(packed) ? 0.5 * g_snowed : g_snowed); // (a crown: half of it)
    }
    if (!light_lit(light)) {
        return albedo * sky_radiance(f, n);
    }
    const float sun = light_sun(light) ? saturate(dot(n, f.sun_direction.xyz)) : 0.0;
    return albedo * (f.sun_light.rgb * (sun / k_gi_pi) + unpack_light(light) + lamp);
}

// Water's Fresnel (n 1.33) for an eye looking along `dir` down at it, and
// the sky it mirrors there.
float water_fresnel(float3 dir) {
    const float c = saturate(-dir.y);
    return 0.02 + 0.98 * pow(1.0 - c, 5.0);
}
float3 water_sky(Frame f, float3 dir) { return sky_radiance(f, float3(dir.x, abs(dir.y), dir.z)); }

// What a filled voxel sends back towards a cone looking along `dir`: its
// diffuse light (`n` the face's normal, `light` and `lamp` that face's
// words: a thin voxel's face_normal and face_slot); water seen from above
// mirrors the sky as well (what it mirrors taken from what comes up through it).
float3 voxel_seen_face(Frame f, uint packed, float3 n, uint light, float3 lamp, float3 dir) {
    float3 c = voxel_radiance(f, packed, n, light, lamp);
    if (water_voxel(packed) && dir.y < 0.0) {
        const float fresnel = water_fresnel(dir);
        c = c * (1.0 - fresnel) + fresnel * water_sky(f, dir);
    }
    return c;
}
// ...a thin voxel met on the face towards the cone (face_slot towards -dir: reflections).
float3 voxel_seen(Frame f, uint packed, uint light, float3 lamp, float3 dir) {
    return voxel_seen_face(f, packed, seen_normal(packed, dir), light, lamp, dir);
}

// The same for the bounce light's cones (voxel_light.slang's gather), from
// the side the cone meets: a solid voxel's light is its lit face's, as its sun bit and light word
// were found on the side its normal faces, so a cone meeting it from behind (a room's inside
// meeting its sunlit roof or wall) sees none of it. Before, the inside of a shut box was lit about
// two stops under open daylight whatever its walls' thickness (indoor/outdoor probe, the owner's
// machine, 2026-12-24). Met from its front or side on, all of it: a diffuse face is as bright seen
// at a grazing angle as head on (the cone's share of it is its occupancy's), and a wide cone meets
// flat ground side on far off. (Cut at side on, a sunlit street went black to every wall's
// horizontal cones and open walls lit 2.7 times too dark: the cube probe, 2026-12-24.) From a
// little past side on (k_facing_back) none, an occluder only. A thin voxel (opposite faces
// cancelled, voxel::pack_thin_voxel) is met on the face on the side the cone came from (towards its
// origin: face_normal, face_slot), with that face's light, and then as a solid voxel facing that
// way: a room's thin wall gives its inside the inside's light, the street the sunlit outside's,
// and a cone side on to it or leaving it never takes the other side's. (Its one
// light word, found facing up, and taken only by cones coming down on it, made the sunlit face of
// a wall a voxel thick at a coarse level an occluder to the street beside it: the shaded street's
// bounce light stepped where the levels changed, the WARP street test, 2026-12-24.) (Reflections
// keep voxel_seen: what they mirror is seen across a wide cone or at grazing angles.)
static const float k_facing_back = 0.1;  // dot(normal, dir) from where none is seen (behind it)
static const float k_facing_slope = 10.0; // all of it at side on, none at k_facing_back
float3 voxel_seen_lit_face(Frame f, uint packed, float3 n, uint light, float3 lamp, float3 dir) {
    float3 c = voxel_seen_face(f, packed, n, light, lamp, dir);
    if (!water_voxel(packed) && !cut_voxel(packed)) {
        c *= saturate(k_facing_slope * (k_facing_back - dot(n, dir)));
    }
    return c;
}

// How far under the ground the voxel being lit starts its cones, 0 to 1 (voxel_light.slang). The voxel
// world holds the land as a sheet with nothing below it, so a cone from under it that leaves the voxel
// world has found no sky: a tunnel's walls, in voxels as coarse as they are thick, start theirs outside
// them, and took the open sky's light there (a tunnel 15 m down was lit from 40 m on like an overcast day,
// 12-25). Only one going up may have (out of a hole, a shaft: all of it from k_under_slope's inverse on),
// or one that comes out over the land on its way (a tunnel's mouth in a hillside: g_land).
static float g_under = 0.0;
// How much of the open sky it does not get at all, whichever way it is met (voxel_light.slang's buried).
static float g_buried = 0.0;
static const float k_under_slope = 5.0;

static LandMap g_land = { 0u, 0u, float2(0.0, 0.0), false };

// Whether a way out from `origin` (under the land) along `dir`, nothing in it, comes over the land.
bool comes_out(float3 origin, float3 dir) {
    for (float t = 8.0; t < 300.0; t *= 2.0) {
        float over;
        if (over_land(g_land, origin + dir * t, over) && over > 0.0) {
            return true;
        }
    }
    return false;
}

// What a filled voxel does to a cone's sample at `p` (its centre `centre`, its size `size`; `n`, `light`
// and `lamp` its face's on the side of the cone's origin: face_normal, face_slot): rgb what it sends back
// along `dir`, a how much of the sample it fills (both times its opacity). A solid
// voxel facing away from the cone with the sample on its front side is one the cone has passed by,
// not one it meets from behind: a coarse sample is wider than the gap above the surface it leaves,
// and caught the ground under a cone going up from a wall's foot, or the wall behind a cone going
// out from the ground at it. Before, those were black occluders there (the foot of a big shaded
// wall lit about half as much as with no facing at all: the cube probe, 2026-12-24); now nothing
// (the foot back to 0.8 of that, rooms at noon still 2.4 stops under outside, sealed boxes, with
// eaves or a thick roof on a thin ceiling too, as dark as before; 1 or 2 here gave back less, and
// asking that the cone also started in front of the centre gave back none). From behind the face (a
// room's cone at its wall's outer face) it still only shades.
// Under the ground (g_under) the land's own sheet over where the cone started is met from behind and stops
// it, wherever the sample falls: passed by, it let the whole sky down into a tunnel's roof. (Not a floor
// or a stair below it: those are passed by as ever.)
static const float k_passed_by = 4.0; // how fast it goes once the sample is in front of the centre (per voxel: all of it a quarter voxel on)
static const float k_hidden_at = 4.0; // metres under the land from where its top is not seen at all
static const float k_tops_from = 7.0; // metres a voxel: finer ones hold a tunnel or the land, not both
float4 voxel_met(Frame f, uint stand_ins, uint packed, float3 n, uint light, float3 lamp, float3 dir, float3 origin, float3 p,
                 float3 centre, float size) {
    g_snowed = snowed_at(f, n, centre, size, origin, dir);
    float4 met = voxel_opacity_now(stand_ins, packed) * float4(voxel_seen_lit_face(f, packed, n, light, lamp, dir), 1.0);
    if (!water_voxel(packed) && !cut_voxel(packed)) {
        const float away = 1.0 - saturate(k_facing_slope * (k_facing_back - dot(n, dir)));
        const float roof = n.y > 0.5 && centre.y > origin.y + 0.5 * size ? g_under : 0.0;
        met *= 1.0 - away * (1.0 - roof) * saturate(k_passed_by * dot(n, p - centre) / size);
        // From under the land its lit top is not seen: a level cone far down a tunnel met it side on, in voxels
        // that hold the land and the tunnel both. (Not where the sample is over the land or near it: the ground outside
        // a tunnel's mouth is. A voxel all under the land, g_buried, sees the top of nothing that reaches over it.)
        if (g_under > 0.0 && size > k_tops_from && n.y > 0.5) {
            float hidden = centre.y + 0.5 * size > origin.y ? g_buried : 0.0;
            float top;
            float here;
            if (over_land(g_land, centre + float3(0.0, 0.5 * size, 0.0), top) && top > 0.0 && over_land(g_land, p, here)) {
                hidden = max(hidden, g_under * saturate(here / -k_hidden_at));
            }
            met.rgb *= 1.0 - hidden;
        }
    }
    return met;
}

// How much a voxel stops a cone going along `dir` that crosses one voxel's depth of it filled whole
// (an optical depth: 1 - exp(-this) is stopped). A voxel stands for a sheet of surface facing `n`: met
// head on it is a wall and nearly all is stopped; along the sheet the cone runs beside it, sample after
// sample, and each would stop some again (the ground under a cone level with it made the foot of every
// shaded wall 0.6 times as light as it should be). Picked by holding a model of these cones on the
// CPU against ray-traced rooms, shut boxes and walls (2026-12-24).
static const float k_depth_across = 6.0;
static const float k_depth_along = 0.1;
float voxel_depth(uint packed, float3 n, float3 dir) {
    return water_voxel(packed) || cut_voxel(packed) ? k_depth_across
                                                    : lerp(k_depth_along, k_depth_across, abs(dot(n, dir)));
}

// How much of a cone a sample may have stopped at most, in all: the part of it that is filled (`met_a`)
// and as much again as what it meets faces the cone (from `depth`, its voxel_depth times `met_a`). What a
// cone runs beside (the street under one that climbs slowly from a wall's foot) takes the share of it that
// is under the street and no more, however many samples touch it: adding them up shut out most of the low
// sky, and shaded walls were a third too dark.
float most_stopped(float met_a, float depth) {
    const float across = saturate((depth / met_a - k_depth_along) / (k_depth_across - k_depth_along));
    return saturate(met_a + across);
}

// Whether a filled voxel (its face's normal `n` on the cone's side) is the surface the cone leaves
// (`ground`: unit normal, offset) and not something it meets: its centre less than half a voxel above
// the plane, a coarse voxel being fuller than what it holds. Not one that faces the cone, which is
// never its own surface: a wall across from a cone that hugs the floor, the ceiling over a wall's
// top (left out, coarse walls let the daylight into a shut room at its edges).
static const float k_own_facing = -0.25;
bool own_surface(float4 ground, float3 centre, float size, float3 n, float3 dir) {
    return dot(ground.xyz, centre) - ground.w < 0.5 * size && dot(n, dir) >= k_own_facing;
}

// The sea (Frame::sea_level). Met by a cone going down across it from
// above: deep water's colour lit by the sun and the sky overhead, and its
// mirror of the sky; nothing under it is seen. Met going up across it
// from under it: the water's glow, dimmer (the light that gets down).
static const float3 k_sea_color = float3(0.02, 0.05, 0.06); // (WaterLook's default; the seas' own looks are not in the frame)
bool sea_crossed(Frame f, float3 origin, float3 dir, float t) {
    if (f.sea_level <= k_no_sea) {
        return false;
    }
    const float y = origin.y + dir.y * t;
    return (dir.y < 0.0 && origin.y > f.sea_level && y <= f.sea_level) ||
           (dir.y > 0.0 && origin.y < f.sea_level && y >= f.sea_level);
}
float3 sea_seen(Frame f, float3 dir) {
    const float sun = saturate(f.sun_direction.y);
    const float3 glow = k_sea_color * (f.sun_light.rgb * (sun / k_gi_pi) + sky_radiance(f, float3(0.0, 1.0, 0.0)));
    if (dir.y > 0.0) {
        return glow * 0.5; // from under the sea: what reaches back down through it
    }
    const float fresnel = water_fresnel(dir);
    return glow * (1.0 - fresnel) + fresnel * water_sky(f, dir);
}

// The voxel at a camera-relative point on the finest level from `min_level`
// up whose window holds it (a slot not built yet: the next coarser level).
// False past the coarsest window. `level` is the level looked at; `index`
// and `voxel` place a filled one (pool index, voxel in the brick), `centre`
// its centre (camera-relative).
bool voxel_at(VoxelWorld w, ByteAddressBuffer levels, ByteAddressBuffer pool, ByteAddressBuffer table, float3 p,
              uint min_level, out uint level, out bool filled, out uint index, out uint voxel, out float3 centre) {
    centre = p;
    level = 0u;
    filled = false;
    index = k_no_brick;
    voxel = 0u;
    const int n = int(w.bricks_per_axis);
    const uint slots = uint(n * n * n);
    const uint count = min(w.level_count, k_max_levels);
    for (uint i = min_level; i < count; ++i) {
        const Level l = load_level(levels, w.levels_offset, i);
        const int3 b = int3(floor((p - l.origin) / l.brick_size));
        if (any(b < int3(0, 0, 0)) || any(b >= int3(n, n, n))) {
            continue;
        }
        const uint found = table.Load((i * slots + slot_of(l.brick + b, n)) * 4);
        if (found == k_unbuilt) {
            continue;
        }
        level = i;
        if (found == k_no_brick) {
            return true;
        }
        const float size = l.brick_size / 8.0;
        const float3 brick_min = l.origin + float3(b) * l.brick_size;
        const int3 v = clamp(int3(floor((p - brick_min) / size)), int3(0, 0, 0), int3(7, 7, 7));
        const uint at = uint(v.x + 8 * (v.y + 8 * v.z));
        const uint word = pool.Load(found * k_brick_bytes + (at >> 5) * 4);
        filled = ((word >> (at & 31u)) & 1u) != 0u;
        centre = brick_min + (float3(v) + 0.5) * size;
        index = found;
        voxel = at;
        return true;
    }
    return false;
}

// The light word a cone takes for a face not lit yet (`level`, the voxel's `centre`, the face's normal
// `n`): the same surface's on the next coarser level that has it lit, whose window came by here long
// before. None (under the ground): lit by nothing, and the bounces to come fill it in. The sky's colours stood in before,
// and each round of the bricks took only as much off as the walls swallow: whoever walked along a tunnel
// deep under the ground had an overcast day's light on its walls all the way, bricks coming in ahead of
// the eye faster than it died away (the owner's machine, 2026-12-25).
uint stand_in_word(VoxelWorld w, RWByteAddressBuffer light, ByteAddressBuffer levels, ByteAddressBuffer pool,
                   ByteAddressBuffer table, uint level, float3 centre, float3 n) {
    uint i = level + 1u;
    [loop]
    while (i < min(w.level_count, k_max_levels)) {
        uint used;
        bool filled;
        uint index;
        uint voxel;
        float3 at;
        if (!voxel_at(w, levels, pool, table, centre, i, used, filled, index, voxel, at)) {
            break;
        }
        if (filled) {
            const uint packed = pool.Load(index * k_brick_bytes + 64 + voxel * 4);
            const uint word = light.Load(face_slot(index, voxel, packed, n) * 4);
            if (light_lit(word) && dot(face_normal(packed, n), n) > 0.5) {
                return word;
            }
        }
        i = used + 1u;
    }
    // (Over the ground, where the sky is the likelier guess: as not lit, the sky's.)
    return g_under > 0.0 ? 1u << 27 : 0u;
}

// What a cone's sample at camera-relative `p` meets on `level`: the
// 2 x 2 x 2 voxels around the point, weighted by distance, so the answer
// changes smoothly as the point moves (the nearest voxel alone made every
// voxel whose sample fell in the same coarse voxel take the same light, and
// the next one over another: squares of light on the ground). rgb: what the
// filled ones send back along `dir`, a: how much of the sample they fill
// (both times their weights). `ground` leaves out the cone's own surface
// (trace_cone). Bricks not built yet count as empty. `nearest` is the
// nearest voxel's answer and `brick` its brick's pool index: returned as it
// is within half a voxel of the window's edge, where the eight are not all
// inside.
float4 voxels_around(VoxelWorld w, RWByteAddressBuffer light, Frame f, ByteAddressBuffer levels, ByteAddressBuffer pool,
                     ByteAddressBuffer table, float3 origin, float3 p, float3 dir, float4 ground, uint level,
                     float4 nearest, uint brick, inout float depth) {
    const Level l = load_level(levels, w.levels_offset, level);
    const int n = int(w.bricks_per_axis);
    const uint slots = uint(n * n * n);
    const int edge = n * 8;
    const float size = l.brick_size / 8.0;
    const float3 g = (p - l.origin) / size - 0.5;
    const int3 base = int3(floor(g));
    const float3 within = g - float3(base);
    float4 met = nearest;
    if (all(base >= int3(0, 0, 0)) && all(base + 1 < int3(edge, edge, edge))) {
        met = float4(0.0, 0.0, 0.0, 0.0);
        depth = 0.0;
        // All eight in one empty brick (most samples: open air): nothing.
        const bool open = brick == k_no_brick && all((base >> 3) == ((base + 1) >> 3));
        if (!open) {
            for (uint c = 0; c < 8; ++c) {
                const int3 o = int3(int(c & 1u), int((c >> 1) & 1u), int(c >> 2));
                const float3 t3 = lerp(1.0 - within, within, float3(o));
                const float wt = t3.x * t3.y * t3.z;
                const int3 v = base + o;
                const uint index = table.Load((level * slots + slot_of(l.brick + (v >> 3), n)) * 4);
                bool take = wt > 0.0 && index < k_unbuilt;
                const int3 local = v & 7;
                const uint at = uint(local.x + 8 * (local.y + 8 * local.z));
                if (take) {
                    const uint word = pool.Load(index * k_brick_bytes + (at >> 5) * 4);
                    take = ((word >> (at & 31u)) & 1u) != 0u;
                }
                const float3 centre = l.origin + (float3(v) + 0.5) * size;
                if (take) {
                    const uint packed = pool.Load(index * k_brick_bytes + 64 + at * 4);
                    const float3 vn = face_normal(packed, origin - centre);
                    if (own_surface(ground, centre, size, vn, dir)) {
                        continue;
                    }
                    // (A thin voxel: its face on the cone's side.)
                    const uint slot = face_slot(index, at, packed, origin - centre);
                    uint lw = light.Load(slot * 4);
                    if (!light_lit(lw)) {
                        lw = stand_in_word(w, light, levels, pool, table, level, centre, vn);
                    }
                    const float3 lamp = voxel_lamp(w, slot);
                    const float4 here = wt * voxel_met(f, w.stand_ins, packed, vn, lw, lamp, dir, origin, p, centre, size);
                    met += here;
                    depth += here.a * voxel_depth(packed, vn, dir);
                }
            }
        }
    }
    return met;
}

// Cones: how many a hemisphere, the tan of their half angle, how much stopped counts as all, how
// many metres finer than half their width their samples are (see trace_cone), and how many voxels
// a step through empty air may be.
static const uint k_cones = 5;
static const float k_cone_tan = 0.3;
// ...from under the ground (g_under): narrower, and over the hemisphere to its rim. Down a tunnel its mouth
// is all the light there is, and a cone wider than it is lost on the walls round it: 12 m in it was 1.8
// stops darker than ray traced, now 0.6 (6 m: 0.7, now 0.2; a model on the CPU, 2026-12-26). A tunnel with
// no way out is as dark as before. About twice the samples, and only down there. Past k_cone_under_reach metres
// it widens as any: else its short steps ran out some 150 m on, and what they had not reached counted as sky.
static const float k_cone_tan_under = 0.15;
static const float k_cone_under_reach = 24.0;
static const float k_cone_stopped = 0.95;
static const float k_cone_near = 2.0;
static const uint k_cone_steps = 64;
static const uint k_cone_steps_under = 128;
static const float k_cone_open_step = 1.5;
// RenderSettings::gi_smooth_cones (set by the pass that lights voxels).
static bool g_smooth_cones = true;

// The light arriving along a cone from `origin` (camera-relative) along
// `dir` (unit), from `t` on, sampling levels `min_level` and up with
// samples about half as wide as the cone. Filled voxels whose centre is
// less than half a voxel above `ground` (the plane of the surface the cone
// leaves: unit normal, offset) are its own surface, coarse voxels being
// fuller than what they hold: left out. Whatever gets through comes from
// the sky.
float3 trace_cone(VoxelWorld w, RWByteAddressBuffer light, Frame f, float3 origin, float3 dir, float4 ground,
                  uint min_level, float t) {
    ByteAddressBuffer levels = read_buffer(w.levels);
    ByteAddressBuffer pool = read_buffer(w.pool);
    ByteAddressBuffer table = read_buffer(w.table);
    const uint count = min(w.level_count, k_max_levels);
    const float voxel0 = load_level(levels, w.levels_offset, 0).brick_size / 8.0;
    float3 color = float3(0.0, 0.0, 0.0);
    float a = 0.0;
    float before = 0.0; // the step that led to this sample
    const float near_tan = lerp(k_cone_tan, k_cone_tan_under, g_under);
    const uint steps = g_under > 0.0 ? k_cone_steps_under : k_cone_steps;
    for (uint s = 0; s < steps && a < k_cone_stopped; ++s) {
        const float width = 2.0 * (near_tan * min(t, k_cone_under_reach) + k_cone_tan * max(t - k_cone_under_reach, 0.0));
        // About half the cone's width; nearer, up to a quarter (a room's far side in voxels a room does
        // not fill: at 2 m a voxel a whole room was solid, and light from its window or a hole blown in
        // it did not cross it).
        const float aim = max(width * 0.25, width * 0.5 - k_cone_near);
        const float wanted = floor(log2(max(aim / voxel0, 1.0)));
        const uint level = min(max(uint(wanted), min_level), count - 1u);
        uint used;
        bool filled;
        uint index;
        uint voxel;
        float3 centre;
        if (sea_crossed(f, origin, dir, t)) {
            return color + (1.0 - a) * sea_seen(f, dir); // (the sea: all the rest)
        }
        if (!voxel_at(w, levels, pool, table, origin + dir * t, level, used, filled, index, voxel, centre)) {
            break; // past the coarsest window
        }
        const float size = load_level(levels, w.levels_offset, used).brick_size / 8.0;
        float4 met = float4(0.0, 0.0, 0.0, 0.0);
        float depth = 0.0;
        uint packed = 0u;
        float3 vn = dir;
        if (filled) {
            packed = pool.Load(index * k_brick_bytes + 64 + voxel * 4);
            vn = face_normal(packed, origin - centre);
            filled = !own_surface(ground, centre, size, vn, dir);
        }
        if (filled) {
            const uint slot = face_slot(index, voxel, packed, origin - centre); // (a thin voxel: its face on the cone's side)
            uint lw = light.Load(slot * 4);
            if (!light_lit(lw)) {
                lw = stand_in_word(w, light, levels, pool, table, used, centre, vn);
            }
            const float3 lamp = voxel_lamp(w, slot);
            met = voxel_met(f, w.stand_ins, packed, vn, lw, lamp, dir, origin, origin + dir * t, centre, size);
            depth = met.a * voxel_depth(packed, vn, dir);
        }
        if (g_smooth_cones && used > min_level) {
            // Coarser than the voxel being lit: its neighbours' samples fall
            // in the same coarse voxels, so the nearest one alone would step.
            // (On its own level each voxel's samples sit in the grid as its
            // neighbours' do, a voxel over.)
            met = voxels_around(w, light, f, levels, pool, table, origin, origin + dir * t, dir, ground, used, met, index,
                                depth);
        }
        // No step longer than a voxel beside something (a longer one could go over a wall a voxel thick
        // and half miss it), up to one and a half in the open (seen by the blend, which reaches a
        // voxel on: the nearest voxel alone says nothing of the next; at two, walls between two samples let
        // the sky into shut rooms). What is met stops the cone by the way that led to it.
        float along = clamp(width * 0.5, size * 0.5, size);
        if (met.a > 1e-5) {
            const float through = (1.0 - a) * (1.0 - exp(-depth * (before > 0.0 ? before : along) / size));
            const float stopped = min(through, max(most_stopped(met.a, depth) - a, 0.0));
            color += stopped * (met.rgb / met.a);
            a += stopped;
        } else {
            along = max(along, min(width * 0.5, (g_smooth_cones && used > min_level ? k_cone_open_step : 1.0) * size));
        }
        before = along;
        t += along;
    }
    // (A cone stopped but for the last k_cone_stopped sees no sky: what the loop leaves off at is no
    // window. It lit shut rooms with a few hundredths of the open sky.)
    float open = saturate((k_cone_stopped - a) / k_cone_stopped);
    if (open > 0.0 && g_under > 0.0 && dir.y * k_under_slope < 1.0 && !comes_out(origin, dir)) {
        open *= lerp(1.0, saturate(dir.y * k_under_slope), g_under);
    }
    return color + open * (1.0 - g_buried) * sky_radiance(f, dir);
}

// k_cones cones over the hemisphere around `n` from a voxel whose surface's
// plane goes through `centre` (starting at `origin`), spread so that each stands for the same share
// of the light by its cosine (a sunflower's spiral on the disc under the hemisphere). `turn` (0 to 1,
// each): how far this voxel's set is turned about the normal and drawn in or out. Neighbours' sets
// differ and are averaged after (voxel_light.slang), so together they look every way: with one set
// for all, a window the cones hit from here and miss from there lit a wall in blocks.
float3 gather_cones(VoxelWorld w, RWByteAddressBuffer light, Frame f, float3 origin, float3 n, float3 centre,
                    uint min_level, float t, float2 turn) {
    const float4 ground = float4(n, dot(n, centre));
    const float3 helper = abs(n.y) < 0.99 ? float3(0.0, 1.0, 0.0) : float3(1.0, 0.0, 0.0);
    const float3 tx = normalize(cross(helper, n));
    const float3 ty = cross(n, tx);
    float3 sum = float3(0.0, 0.0, 0.0);
    for (uint k = 0; k < k_cones; ++k) {
        const float out2 = (float(k) + lerp(0.15, 0.001, g_under) + lerp(0.7, 0.998, g_under) * turn.y) / float(k_cones);
        const float phi = float(k) * 2.39996323 + turn.x * 2.0 * k_gi_pi;
        const float3 dir = n * sqrt(1.0 - out2) + (tx * cos(phi) + ty * sin(phi)) * sqrt(out2);
        sum += trace_cone(w, light, f, origin, dir, ground, min_level, t);
    }
    return sum / float(k_cones);
}

// --- Shading's lookup -----------------------------------------------------

// The voxel at `v`'s packed normal (from the level's window's corner, `n_axis` bricks an axis); 0: nothing
// there, or outside the window or not built yet.
uint voxel_faces(Level l, uint level, int n_axis, ByteAddressBuffer pool, ByteAddressBuffer table, int3 v) {
    if (any(v < int3(0, 0, 0)) || any(v >= int3(1, 1, 1) * (n_axis * 8))) {
        return 0u;
    }
    const uint slots = uint(n_axis * n_axis * n_axis);
    const uint index = table.Load((level * slots + slot_of(l.brick + (v >> 3), n_axis)) * 4);
    if (index >= k_unbuilt) {
        return 0u;
    }
    const int3 local = v & 7;
    const uint at = uint(local.x + 8 * (local.y + 8 * local.z));
    if (((pool.Load(index * k_brick_bytes + (at >> 5) * 4) >> (at & 31u)) & 1u) == 0u) {
        return 0u;
    }
    return pool.Load(index * k_brick_bytes + 64 + at * 4);
}

// The light around a surface point (camera-relative, normal `n`) on one
// level: the lit voxels of the 2 x 2 x 2 around it, weighted by distance
// and by how much they face the same way
// (a wall's other side, or the floor under a wall, does not count). rgb:
// the weighted sum, a: the weights' (0: nothing lit there).
// `beside`: a solid surface's (voxel_bounce). `around`: the same over the lit voxels that do not face away (those
// side on count in full). `flat`: a flat solid surface's; `edges`: then what the voxels turned past some 18 to 25
// degrees give, and they are not in the sum. They stand at an edge, between two of its faces, and their cones look
// round the corner: a dark room's wall had a pale rim a voxel wide round each window. (Not for a round thing: all of
// a trunk's voxels are turned, and a wood's bounce light took a twentieth longer.) rgb: the sum, a: the weights'.
float4 bounce_on_level(VoxelWorld w, RWByteAddressBuffer light, ByteAddressBuffer levels, ByteAddressBuffer pool,
                       ByteAddressBuffer table, uint level, float3 p, float3 n, bool beside, bool flat,
                       out float4 edges, out float4 around) {
    edges = float4(0.0, 0.0, 0.0, 0.0);
    around = float4(0.0, 0.0, 0.0, 0.0);
    const Level l = load_level(levels, w.levels_offset, level);
    const int n_axis = int(w.bricks_per_axis);
    const uint slots = uint(n_axis * n_axis * n_axis);
    const float size = l.brick_size / 8.0;
    // At the point itself, not pushed out along the normal: a surface on a
    // voxel boundary (its voxel on one side, whichever way it faces) still
    // gets half the weight.
    const float3 g = (p - l.origin) / size - 0.5;
    const int3 base = int3(floor(g));
    const float3 within = g - float3(base);
    float3 sum = float3(0.0, 0.0, 0.0);
    float weight = 0.0;
    const int edge = n_axis * 8;
    for (uint c = 0; c < 8; ++c) {
        const int3 o = int3(int(c & 1u), int((c >> 1) & 1u), int(c >> 2));
        const int3 v = base + o;
        if (any(v < int3(0, 0, 0)) || any(v >= int3(edge, edge, edge))) {
            continue;
        }
        const int3 b = v >> 3;
        const uint index = table.Load((level * slots + slot_of(l.brick + b, n_axis)) * 4);
        if (index >= k_unbuilt) {
            continue; // nothing there, or not built yet
        }
        const int3 local = v & 7;
        const uint at = uint(local.x + 8 * (local.y + 8 * local.z));
        const uint word = pool.Load(index * k_brick_bytes + (at >> 5) * 4);
        if (((word >> (at & 31u)) & 1u) == 0u) {
            continue;
        }
        // (A thin voxel's face on the point's side, a little out along its normal: a room's thin
        // wall's or ceiling's inner face, not its outer, whichever way the point's surface faces.)
        const uint packed = pool.Load(index * k_brick_bytes + 64 + at * 4);
        const float3 toward = p + n * (0.5 * size) - (l.origin + (float3(v) + 0.5) * size);
        const uint lw = light.Load(face_slot(index, at, packed, toward) * 4);
        if (!light_lit(lw)) {
            continue;
        }
        const float3 vn = face_normal(packed, toward);
        const float3 t3 = lerp(1.0 - within, within, float3(o));
        const float near = t3.x * t3.y * t3.z;
        const float facing = dot(n, vn);
        // (Where a wall meets the roof or the floor its voxels face between the two, 45 degrees off
        // either: their cones start inside the other and see what is behind it, and their light drew a
        // bright line along a room's edges. So on a solid surface a voxel past 18 degrees with a filled
        // one before it, the way the surface faces, does not count. One at a crate's edge, open before
        // it, does.)
        float turned = saturate(facing * 1.25 - 0.25);
        if (beside && turned > 0.0 && facing < 0.95 && voxel_faces(l, level, n_axis, pool, table, v + int3(round(n))) != 0u) {
            turned = 0.0;
        }
        const float whole = near * turned;
        const float wt = flat ? whole * saturate(facing * 20.0 - 18.0) : whole;
        const float3 lit = unpack_light(lw);
        edges += (whole - wt) * float4(lit, 1.0);
        sum += wt * lit;
        weight += wt;
        around += (near * saturate(facing * 2.0 + 1.0)) * float4(lit, 1.0);
    }
    return float4(sum, weight);
}

// The light of the same surface a little farther off (up to two voxels, a tent), for a point whose
// nearest voxels face other ways: a wall just under the ceiling, where the voxels hold both. Only voxels
// facing as the point does and within a voxel of its plane count, and none with a face
// between that the way there goes into (the street past a room's wall is as flat as its floor; away from
// the wall is not). As bounce_on_level: rgb the weighted sum, a the weights'. Looked up on a blend's
// first level before the coarser ones, whose voxels at a room's edge hold the outside too.
float4 bounce_along(VoxelWorld w, RWByteAddressBuffer light, ByteAddressBuffer levels, ByteAddressBuffer pool,
                    ByteAddressBuffer table, uint level, float3 p, float3 n) {
    const Level l = load_level(levels, w.levels_offset, level);
    const int n_axis = int(w.bricks_per_axis);
    const uint slots = uint(n_axis * n_axis * n_axis);
    const float size = l.brick_size / 8.0;
    const float3 g = (p - l.origin) / size - 0.5;
    const int3 base = int3(floor(g));
    const int edge = n_axis * 8;
    // What stands on the surface is looked for a voxel out from it (`out_of`; in the voxel's own row where
    // the surface runs along the voxels, `across` 0 there: one on a boundary may be in either). From a
    // little towards the eye (at the origin): a point where two faces meet may lie a hair inside the other,
    // on a boundary in the wrong voxel, and drew a dashed line along a room's edges (the owner's machine,
    // 2026-12-25).
    const int3 out_of = int3(round(n));
    const int3 across = int3(abs(n) <= 0.9);
    const float3 eye = n * dot(p, n) - p;
    const float eye_far = max(max(abs(eye.x), abs(eye.y)), abs(eye.z));
    const float3 start = g + eye * (0.12 / max(eye_far, 0.12 * size));
    float4 sum = float4(0.0, 0.0, 0.0, 0.0);
    // (Neighbours share a brick, and most ways there the cells they cross: each is looked up again only
    // where it is another than the one before.)
    int3 last_brick = int3(-1, -1, -1);
    uint index = k_unbuilt;
    int3 stood_cell = int3(-2, -2, -2); // (no array: one indexed in a loop spills, slowly on software GPUs)
    int3 halfway_cell = int3(-2, -2, -2);
    uint stood_faces = 0u;
    uint halfway_faces = 0u;
    for (uint c = 0; c < 64; ++c) {
        const int3 v = base + int3(int(c & 3u), int((c >> 2) & 3u), int(c >> 4)) - 1;
        const float3 off = g - float3(v); // voxels, from its centre to the point
        const float3 tent = max(2.0 - abs(off), 0.0);
        // (A half: trusted whole where one or two voxels at a room's corner are left; and fading out half a
        // voxel to a voxel off its plane.)
        const float near = tent.x * tent.y * tent.z * 0.5 * saturate(2.0 - 2.0 * abs(dot(off, n)));
        if (near <= 0.0 || any(v < int3(0, 0, 0)) || any(v >= int3(edge, edge, edge))) {
            continue;
        }
        const int3 brick = v >> 3;
        if (any(brick != last_brick)) {
            last_brick = brick;
            index = table.Load((level * slots + slot_of(l.brick + brick, n_axis)) * 4);
        }
        if (index >= k_unbuilt) {
            continue;
        }
        const int3 local = v & 7;
        const uint at = uint(local.x + 8 * (local.y + 8 * local.z));
        if (((pool.Load(index * k_brick_bytes + (at >> 5) * 4) >> (at & 31u)) & 1u) == 0u) {
            continue;
        }
        const uint packed = pool.Load(index * k_brick_bytes + 64 + at * 4);
        const float3 toward = (off + 0.5 * n) * size;
        const float same = saturate(dot(n, face_normal(packed, toward)) * 5.0 - 4.0);
        if (same <= 0.0) {
            continue;
        }
        const float3 go = n * dot(off, n) - off; // along the surface, to it
        bool stopped = false;
        // Where the point stands, and halfway. (A loop, not written out twice: every surface's shader holds this.)
        [loop] for (uint h = 0u; h < 2u && !stopped; ++h) {
            const float3 stand = h == 0u ? start : (start + float3(v)) * 0.5;
            const int3 cell = int3(floor(stand + 0.5));
            const int3 crossed = cell * across + v * (1 - across) + out_of;
            uint faces = h == 0u ? stood_faces : halfway_faces;
            if (any(crossed != (h == 0u ? stood_cell : halfway_cell))) {
                faces = voxel_faces(l, level, n_axis, pool, table, crossed);
                if (h == 0u) {
                    stood_cell = crossed;
                    stood_faces = faces;
                } else {
                    halfway_cell = crossed;
                    halfway_faces = faces;
                }
            }
            if (faces == 0u) {
                continue;
            }
            // Axis by axis (where faces meet, a voxel's normal is a mix, and may take in a face's hidden
            // end): in the point's own row its faces are turned to the eye, which sees the point, and stop
            // only the way into them; in another's, any stops the way.
            const float3 fn = unpack_normal(faces);
            const float3 way = go * (fn - n * dot(fn, n));
            const float3 turned = fn * eye;
            const bool3 own = cell == int3(floor(start + 0.5));
            const float3 against = float3(own.x ? (turned.x < 0.0 ? -way.x : way.x) : -abs(way.x),
                                          own.y ? (turned.y < 0.0 ? -way.y : way.y) : -abs(way.y),
                                          own.z ? (turned.z < 0.0 ? -way.z : way.z) : -abs(way.z));
            stopped = dot(min(against, 0.0), float3(1.0, 1.0, 1.0)) < -0.1;
        }
        if (stopped) {
            continue;
        }
        const uint lw = light.Load(face_slot(index, at, packed, toward) * 4);
        if (light_lit(lw)) {
            sum += near * same * float4(unpack_light(lw), 1.0);
        }
    }
    return sum;
}

// How far a point is inside a level's window (metres; negative: outside).
float inside_window(Level l, float3 p, int n) {
    const float window = l.brick_size * float(n);
    const float3 lo = p - l.origin;
    const float3 hi = l.origin + window - p;
    return min(min(min(lo.x, lo.y), lo.z), min(min(hi.x, hi.y), hi.z));
}

// One level's lookup (bounce_on_level) added to a blend of levels, finest
// first: each level fills what the finer ones left untrusted (a weight of
// a quarter or more is trusted whole), so where a level's voxels beside a
// point mostly face another way (the ground at the foot of a crate, whose
// voxels there are the crate's) the coarser level's light fades in, with
// no step where the lookup would have switched level. `sum`: the light
// times its trust, `have`: the trust so far.
void bounce_add(float4 got, inout float3 sum, inout float have) {
    if (got.w >= 1e-4) {
        const float trust = (1.0 - have) * saturate(got.w * 4.0);
        sum += trust * (got.rgb / got.w);
        have += trust;
    }
}

// What trust a blend still lacks, from its first level's lit voxels side on
// to the surface (bounce_on_level's `around`), no brighter than the sky's
// light it takes the place of (`open`): it only ever darkens. (A thin
// wall's voxel held the light of its sunlit outer face: left as it was, a
// ceiling's edge beside it shone; the owner's machine, 2026-12-23.)
void bounce_beside(float4 around, float3 open, inout float3 sum, inout float have) {
    if (have < 1.0 && around.a >= 1e-4) {
        const float fill = (1.0 - have) * saturate(around.a * 4.0);
        const float3 lit = around.rgb / around.a;
        const float3 k_bright = float3(0.2126, 0.7152, 0.0722);
        sum += fill * lit * min(1.0, dot(open, k_bright) / max(dot(lit, k_bright), 1e-6));
        have += fill;
    }
}

// How deep under the land the point asking is, 0 to 1 (resolve.slang's cs_bounce sets it). Voxels of 16 m and more
// (k_deep_levels on) hold the land and a tunnel under it both, and are lit as the land: nothing for such a point.
static float g_deep = 0.0;
static const uint k_deep_levels = 6u;

// The bounce and sky light reaching a surface point, from the finest level
// that holds it (two voxels in) and the next ones up (bounce_add);
// blended with the same lookup a level up over the last brick before the
// window's edge, so moving windows show no seams. rgb: the light, a: how
// much to trust it (0: nothing lit around here, use the sky colours).
// `beside` (a solid surface's lookup; not a leaf's, a strand's or a
// puff's, which face every way among their voxels): where the levels'
// voxels do not face the surface's way (the ground at a trunk's foot,
// whose voxels there are the trunk's on every level that holds it), what
// trust is missing is taken from the lit voxels side on to it, the first
// level's of each blend: the light of the place, in shade if they are (not
// a wall's other side: voxels facing away stay out). Left to the sky's
// colours it showed a pale rim round every trunk in a shaded wood (the
// owner's machine, 2026-12-23), of the sky's light along `n` (`f`'s) where
// there is something to fill. Before that and before a blend's coarser levels: the same surface's
// voxels a little farther off (bounce_along), where its first level alone does not do.
// `flat`: a solid surface's triangle is flat (resolve.slang's flat_faced), a wall's or a crate's, not a trunk's: its
// edges' voxels come after bounce_along's, on the finest level (bounce_on_level).
float4 voxel_bounce(VoxelWorld w, RWByteAddressBuffer light, Frame f, float3 p, float3 n, bool beside, bool flat) {
    ByteAddressBuffer levels = read_buffer(w.levels);
    ByteAddressBuffer pool = read_buffer(w.pool);
    ByteAddressBuffer table = read_buffer(w.table);
    const int n_axis = int(w.bricks_per_axis);
    const uint count = min(w.level_count, k_max_levels);
    if (count == 0u || n_axis <= 0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    uint level = count;
    for (uint i = 0; i < count; ++i) {
        const Level l = load_level(levels, w.levels_offset, i);
        if (inside_window(l, p, n_axis) >= l.brick_size / 4.0) {
            level = i;
            break;
        }
    }
    if (level == count) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const Level l = load_level(levels, w.levels_offset, level);
    const float inside = inside_window(l, p, n_axis);
    const bool seam = level + 1u < count && inside < 2.0 * l.brick_size;
    // Two blends of at most three levels: from the first level, and at a
    // seam from a level up. Each level's nearest voxels are looked up once (one place in the
    // code: the shader stays small), and only while a blend using it still
    // lacks trust: on open ground one lookup, two at a seam.
    float3 sum = float3(0.0, 0.0, 0.0);
    float have = 0.0;
    float3 sum_up = float3(0.0, 0.0, 0.0);
    float have_up = 0.0;
    float4 around = float4(0.0, 0.0, 0.0, 0.0);
    float4 around_up = float4(0.0, 0.0, 0.0, 0.0);
    const uint most = min(count - level, seam ? 4u : 3u);
    for (uint k = 0; k < most; ++k) {
        const bool first = k < 3u && have < 1.0;
        const bool second = seam && k >= 1u && have_up < 1.0;
        if (!first && !second) {
            break;
        }
        // What faces between two surfaces is told from them, and a surface's light looked for farther
        // along it (bounce_along), on the finest level alone.
        // (Not on coarser levels, 32 m off and more: a room's edges may show a faint line from there, but a wood's ground looked
        // there and all round for each of its points: the bounce light 8.2 ms at 4K on an RTX 5090, 3.6 without.)
        const bool edges = beside && level == 0u && k == 0u;
        float4 beside_here;
        float4 turned;
        float4 here = bounce_on_level(w, light, levels, pool, table, level + k, p, n, edges, edges && flat, turned, beside_here);
        if (level + k >= k_deep_levels) {
            here.rgb *= 1.0 - g_deep;
        }
        if (first) {
            bounce_add(here, sum, have);
        }
        if (k == 0u) {
            around = beside_here;
        } else if (k == 1u) {
            around_up = beside_here;
        }
        if (second) {
            bounce_add(here, sum_up, have_up);
        }
        // The surface a little farther off before a level up.
        if (edges && have < 1.0) {
            bounce_add(bounce_along(w, light, levels, pool, table, 0u, p, n), sum, have);
            bounce_add(turned, sum, have); // (a flat thing no wider than its edges)
        }
    }
    if (beside) {
        // (Each blend from its own first level, before the two are mixed: no step at a seam.)
        const bool lacking = (have < 1.0 && around.a >= 1e-4) || (have_up < 1.0 && around_up.a >= 1e-4);
        if (lacking) {
            float3 open;
            float3 unused;
            ambient_light2(f, n, n, open, unused);
            bounce_beside(around, open, sum, have);
            bounce_beside(around_up, open, sum_up, have_up);
        }
    }
    if (seam) {
        // (Trust-weighted light, so a level with nothing lit gives no colour.)
        const float keep = saturate((inside - l.brick_size) / l.brick_size);
        sum = lerp(sum_up, sum, keep);
        have = lerp(have_up, have, keep);
    }
    return have > 1e-3 ? float4(sum / have, have) : float4(0.0, 0.0, 0.0, 0.0);
}

// RenderSettings::smooth_reflections (set by the passes that trace them).
static bool g_smooth_reflections = true;
// RenderSettings::quick_reflections (shading's own; the water's mirror is never rough enough for it).
static bool g_quick_reflections = false;
// RenderSettings::stored_reflections (shading's own too): voxels' light read as their seen words (pack_seen).
static bool g_stored_reflections = false;

// What a reflection's sample at camera-relative `p` meets on `level` (voxels_around for
// reflections): the 2 x 2 x 2 voxels round the point, weighted by distance, so a ray passing close
// by a voxel takes part of it and the next ray over a little more or less (the nearest voxel alone
// mirrored each coarse voxel as a square: a sunlit wall in a road as a staircase of warm blocks).
// `brick`: the pool index of the brick holding `p` (voxel_at). Held cheap, as a ray along the
// ground takes dozens of steps beside the ground's own voxels: the corners at the cone's own
// surface (`ground`) are dropped before anything is read, and eight in one brick read their
// occupancy from its two to four words. False (nothing done) within half a voxel of the window's
// edge, where the eight are not all inside.
bool voxels_around_reflection(VoxelWorld w, RWByteAddressBuffer light, Frame f, ByteAddressBuffer levels,
                              ByteAddressBuffer pool, ByteAddressBuffer table, float3 from, float3 p, float3 dir,
                              float4 ground, Level l, uint level, uint brick, out float4 met) {
    met = float4(0.0, 0.0, 0.0, 0.0);
    const int n = int(w.bricks_per_axis);
    const uint slots = uint(n * n * n);
    const int edge = n * 8;
    const float size = l.brick_size / 8.0;
    const float3 g = (p - l.origin) / size - 0.5;
    const int3 base = int3(floor(g));
    const float3 within = g - float3(base);
    if (any(base < int3(0, 0, 0)) || any(base + 1 >= int3(edge, edge, edge))) {
        return false;
    }
    const int3 own = int3(floor((p - l.origin) / l.brick_size));
    const bool one = all((base >> 3) == ((base + 1) >> 3)) && all((base >> 3) == own);
    if (one && brick == k_no_brick) {
        return true; // all eight in one empty brick
    }
    // The corners over the cone's own surface (centres half a voxel and more above its plane), from
    // the first corner's height and the plane's slope along each axis: the others are dropped before
    // anything is read or weighed (near the ground most of a step's corners, at most steps).
    const float d0 = dot(ground.xyz, l.origin + (float3(base) + 0.5) * size) - ground.w - 0.5 * size;
    const float3 slope = ground.xyz * size;
    uint above = 0u;
    for (uint k = 0; k < 8; ++k) {
        const float d = d0 + ((k & 1u) != 0u ? slope.x : 0.0) + ((k & 2u) != 0u ? slope.y : 0.0) + ((k & 4u) != 0u ? slope.z : 0.0);
        above |= d >= 0.0 ? (1u << k) : 0u;
    }
    if (above == 0u) {
        return true;
    }
    uint filled = above; // (bit c: corner c may be filled; not known across bricks, loaded below)
    bool known = false;
    if (one && brick < k_unbuilt) {
        known = true;
        const int3 local = base & 7;
        filled = 0u;
        for (uint c = 0; c < 4; ++c) {
            const int y = local.y + int(c & 1u);
            const int z = local.z + int(c >> 1);
            if (((above >> (c * 2u)) & 3u) == 0u) {
                continue; // (both of the row's under the plane)
            }
            const uint row = uint(8 * (y + 8 * z));
            const uint word = pool.Load(brick * k_brick_bytes + (row >> 5) * 4);
            const uint bits = (word >> ((row & 31u) + uint(local.x))) & 3u;
            filled |= bits << (c * 2u);
        }
        filled &= above;
        if (filled == 0u) {
            return true;
        }
    }
    for (uint c = 0; c < 8; ++c) {
        if (((filled >> c) & 1u) == 0u) {
            continue;
        }
        const int3 o = int3(int(c & 1u), int((c >> 1) & 1u), int(c >> 2));
        const float3 t3 = lerp(1.0 - within, within, float3(o));
        const float wt = t3.x * t3.y * t3.z;
        const int3 v = base + o;
        if (wt < 0.02) {
            continue; // (next to no weight)
        }
        const int3 b = v >> 3;
        const uint index = all(b == own) ? brick : table.Load((level * slots + slot_of(l.brick + b, n)) * 4);
        if (index >= k_unbuilt) {
            continue;
        }
        const int3 local = v & 7;
        const uint at = uint(local.x + 8 * (local.y + 8 * local.z));
        if (g_stored_reflections) {
            const uint seen = light.Load(light_slot(index, at, true) * 4);
            if (seen == k_seen_empty && !known) {
                continue;
            }
            if (seen_word(seen)) {
                met += wt * float4(unpack_seen(seen), 1.0);
                continue;
            }
        }
        if (!known) {
            const uint word = pool.Load(index * k_brick_bytes + (at >> 5) * 4);
            if (((word >> (at & 31u)) & 1u) == 0u) {
                continue;
            }
        }
        const uint packed = pool.Load(index * k_brick_bytes + 64 + at * 4);
        const uint slot = face_slot(index, at, packed, -dir);
        const uint lw = light.Load(slot * 4);
        const float3 lamp = voxel_lamp(w, slot);
        g_snowed = snowed_at(f, seen_normal(packed, dir), l.origin + (float3(v) + 0.5) * size, size, from, dir);
        met += wt * voxel_opacity_now(w.stand_ins, packed) * float4(voxel_seen(f, packed, lw, lamp, dir), 1.0);
        met.rgb += wt * voxel_opacity_now(w.stand_ins, packed) * lamp_glow(g_lamp_word);
    }
    return true;
}

// --- Reflections ----------------------------------------------------------

static const uint k_reflection_steps = 48;
static const float k_reflection_alpha = 0.85; // how opaque a filled voxel is to a blended step (coarse voxels are fuller than what they hold)
static const float k_rough_reach = 12.0; // metres, over the cone's tan
static const float k_smooth_step = 1.25; // voxels a blended step
// g_quick_reflections: a cone this wide (its tangent; roughness squared) and wider has met enough
// at k_quick_enough; narrower ones at more and more, up to all of it. Sooner is faster and shows: at
// 0.85 a blurred edge is firmer and what is seen faintly through another thing goes (pictures at 4K).
static const float k_quick_from = 0.1;
static const float k_quick_whole = 0.25;
static const float k_quick_enough = 0.9;

// The light reflected towards a glossy surface point (camera-relative,
// normal `n`): a cone through the lit voxel world along the mirror
// direction `dir`, as wide as the highlight (`cone_tan`, from roughness).
// Samples are at least a sixth of their distance wide, so steps grow by an
// eighth or more and 48 reach a hundred metres and more (an empty brick
// is crossed in one step, so through open air far further); sharper detail
// comes from the screen (reflect.slang). The surface's own voxels (centres
// within a voxel above it) are left out; so are other voxels holding the
// surface's plane, coarse ones further out holding the foot of what
// stands on it too. rgb: the light the voxels gave; a: how much of the
// cone they filled, or are taken to (the rest, the caller's sky or hemisphere).
// `start`: metres along `dir` known empty (the water pass: what the mirrored view drew nothing
// along); the cone begins there, or at its own first step if that is further.
// g_quick_reflections: a rough surface's cone ends once it is mostly filled, the rest taken as more
// of the same. Most of a cone's steps near a wall or the ground are spent on the last, blurred third.
float4 trace_reflection(VoxelWorld w, RWByteAddressBuffer light, Frame f, float3 p, float3 n, float3 dir,
                        float cone_tan, float start = 0.0) {
    ByteAddressBuffer levels = read_buffer(w.levels);
    ByteAddressBuffer pool = read_buffer(w.pool);
    ByteAddressBuffer table = read_buffer(w.table);
    const int n_axis = int(w.bricks_per_axis);
    const uint count = min(w.level_count, k_max_levels);
    uint first = count;
    for (uint i = 0; i < count; ++i) {
        if (inside_window(load_level(levels, w.levels_offset, i), p, n_axis) >= 0.0) {
            first = i;
            break;
        }
    }
    if (first == count || n_axis <= 0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const float voxel0 = load_level(levels, w.levels_offset, 0).brick_size / 8.0;
    const float own = load_level(levels, w.levels_offset, first).brick_size / 8.0;
    const float4 ground = float4(n, dot(n, p) + 0.5 * own);
    float3 color = float3(0.0, 0.0, 0.0);
    float a = 0.0;
    const bool quick = g_quick_reflections && cone_tan > k_quick_from;
    // (What is taken is cut off at `most` exactly: a ray a hair's breadth under it takes next to
    // nothing more, so where cones end is no line across a floor.)
    const float most = quick ? lerp(1.0, k_quick_enough, smoothstep(k_quick_from, k_quick_whole, cone_tan)) : 1.0;
    const float enough = min(most - 1e-4, 0.95);
    bool sea = false;
    float t = max(1.5 * own, start);
    // The top of the filled bricks of every window it samples: a ray rising
    // past it has nothing left to meet (the sky, over open sea, at once);
    // but for the sea's surface above it, seen from under it.
    float top = load_level(levels, w.levels_offset, first).top;
    if ((w.stand_ins & k_no_water) == 0u && f.sea_level > k_no_sea && p.y < f.sea_level) {
        top = max(top, f.sea_level);
    }
    const bool smooth = g_smooth_reflections && (w.stand_ins & k_no_water) == 0u;
    // A cone reaches k_rough_reach over its tan (400 m a mirror's, 48 m at roughness 0.5):
    // further out it is tens of metres wide and what it meets a faint, even glow the hemisphere's
    // light stands in for; what it meets fades out over the last third. Half the steps of a rough
    // road's ray along the ground.
    const bool capped = smooth;
    // (Never under 16 voxels of the surface's own level: a far surface's ray starts 1.5 out.)
    const float reach = max(k_rough_reach / cone_tan, 16.0 * own);
    for (uint s = 0; s < k_reflection_steps && a < enough; ++s) {
        const float wanted_size = max(t * cone_tan, t / 6.0);
        const float wanted = ceil(log2(max(wanted_size / voxel0, 1.0)));
        const uint level = min(max(uint(wanted), first), count - 1u);
        uint used;
        bool filled;
        uint index;
        uint voxel;
        float3 centre;
        // (Not from the water pass: its rays leave the surface, a sea's riding the swell about its level.)
        if ((w.stand_ins & k_no_water) == 0u && sea_crossed(f, p, dir, t)) {
            sea = true; // (all the rest, below)
            break;
        }
        if (dir.y >= 0.0 && p.y + dir.y * t > top) {
            break;
        }
        if (capped && t > reach) {
            break;
        }
        const float fade = capped ? saturate((reach - t) / (reach / 3.0)) : 1.0;
        if (!voxel_at(w, levels, pool, table, p + dir * t, level, used, filled, index, voxel, centre)) {
            break; // past the coarsest window
        }
        const Level at_level = load_level(levels, w.levels_offset, used);
        const float size = at_level.brick_size / 8.0;
        if (index == k_no_brick && used == level) {
            // An empty brick: on to where the ray leaves it (open air takes
            // a dozen steps to the coarsest window's edge, not all 48 a
            // voxel or less apart). Not a coarser one standing in for an
            // unbuilt finer slot: finer bricks in it may be built and hold
            // what it lost.
            const float3 q = p + dir * t;
            const float edge = at_level.brick_size;
            const float3 lo = at_level.origin + floor((q - at_level.origin) / edge) * edge;
            const float3 hi = lo + edge;
            const float3 gone = float3(dir.x > 0.0 ? (hi.x - q.x) / dir.x : dir.x < 0.0 ? (lo.x - q.x) / dir.x : 1e30,
                                       dir.y > 0.0 ? (hi.y - q.y) / dir.y : dir.y < 0.0 ? (lo.y - q.y) / dir.y : 1e30,
                                       dir.z > 0.0 ? (hi.z - q.z) / dir.z : dir.z < 0.0 ? (lo.z - q.z) / dir.z : 1e30);
            t += max(max(t * cone_tan, size * 0.75), min(min(gone.x, gone.y), gone.z) + 0.05 * size);
            continue;
        }
        // Past the first level, the eight voxels round the sample (voxels_around_reflection); a
        // blended sample takes in a voxel either side, so its steps are longer. Not for the water
        // pass: its own surface's voxels are left out below, which the blend does not know.
        float4 met = float4(0.0, 0.0, 0.0, 0.0);
        if (smooth && used > first &&
            voxels_around_reflection(w, light, f, levels, pool, table, p, p + dir * t, dir, ground, at_level, used, index, met)) {
            if (met.a > 1e-4) {
                // As opaque over its longer step as the nearest voxels' shorter steps make a
                // wall (else thin walls let a third of the light past), and in proportion to its
                // coverage: with the coverage in the power a third-covered sample counted double,
                // and a sunlit wall's glow on the road came out too bright and in bands.
                const float opaque = (1.0 - pow(1.0 - k_reflection_alpha, k_smooth_step)) * saturate(met.a) * fade;
                const float part = min((1.0 - a) * opaque, most - a);
                color += part * met.rgb / met.a;
                a += part;
            }
            t += max(t * cone_tan, size * k_smooth_step);
            continue;
        } else {
            if (filled) {
                filled = dot(ground.xyz, centre) - ground.w >= 0.5 * size;
            }
            if (filled) {
                const uint seen = g_stored_reflections ? light.Load(light_slot(index, voxel, true) * 4) : 0u;
                const bool stored = seen_word(seen);
                const uint packed = stored ? 0u : pool.Load(index * k_brick_bytes + 64 + voxel * 4);
                if (stored) {
                    const float part = min((1.0 - a) * k_reflection_alpha * fade, most - a);
                    color += part * unpack_seen(seen);
                    a += part;
                } else if ((w.stand_ins & k_no_water) == 0u || !water_voxel(packed)) {
                    const uint slot = face_slot(index, voxel, packed, -dir);
                    const uint lw = light.Load(slot * 4);
                    const float3 lamp = voxel_lamp(w, slot);
                    const float alpha = k_reflection_alpha * voxel_opacity_now(w.stand_ins, packed) * fade;
                    g_snowed = snowed_at(f, seen_normal(packed, dir), centre, size, p, dir);
                    const float part = min((1.0 - a) * alpha, most - a);
                    color += part * (voxel_seen(f, packed, lw, lamp, dir) + lamp_glow(g_lamp_word));
                    a += part;
                }
            }
        }
        t += max(t * cone_tan, size * 0.75);
    }
    if (quick && a > 0.0) {
        // Filled to `most` is filled; a little of a cone is a little still.
        const float share = a / most;
        const float whole = a + (1.0 - most) * share * share * share * share;
        color *= whole / a;
        a = whole;
    }
    if (sea) {
        color += (1.0 - a) * sea_seen(f, dir);
        a = 1.0;
    }
    return float4(color, a);
}
