// Water's surfaces (water plan W2a, W2b, W3), drawn after shading over a
// copy of the light (rgba16_float, before exposure) that post.slang then
// exposes:
//
// - vs_copy / ps_copy: the light as it is, under everything; where the
//   camera's near plane is under the water it is in (FrameInput::underwater),
//   dimmed by the water between (Beer-Lambert) and hidden by the water's own
//   light (its colour lit by the sun and the sky, dimmer the deeper the
//   light has gone: single scattering), with caustics on what lies under
//   the surface. Pixel by pixel, so the line where the near plane meets the
//   surface splits the screen.
// - vs_copy / ps_line: where that line crosses the picture, the band of
//   water clinging to the lens there, over everything.
// - vs_main / ps_main: the water's triangles (src/water.h packs them,
//   camera-relative, from FrameInput::water_*), each pixel in front of
//   what shading drew there (the scene depth, reverse-Z, tested here: no
//   depth target) shaded as water: a flat surface whose normal is a sum of
//   travelling waves (src/water.cpp's water_waves, faded out where a wave is
//   shorter than a few pixels); what lies under it seen through, bent by
//   the waves (Snell; the unbent pixel where the bent one shows something
//   above the water), its light lost a metre per channel (Beer-Lambert) and
//   replaced, as the water deepens, by the water's own colour lit by the
//   sun and the sky; mirrored by Fresnel's law (n 1.33): what the screen
//   shows along the mirror direction, else a cone through the lit voxel
//   world, else the sky; the sun's (or the moon's) glint, shadowed, and the
//   lamps' highlights; foam where it is shallow; the air over it all (the
//   clear air, fog, clouds, what falls, dust) as shading puts over the
//   scene, the light from under it keeping the air it already had; the
//   sun's light gathered by the waves into caustics on the bed. Seen from
//   below: the world above through Snell's window (the sky along the bent
//   ray, or what the screen shows that way where that lies above the
//   water), beyond it the water mirrored (total internal reflection), then
//   the water between it and the camera as ps_copy's.
//
// Running water (W4a): its waves carried along its flow (flowing_normal),
// rougher and foaming the faster it runs and in rapids (white water on
// the crests); a sloping surface (a river falling) lit as it leans, the
// vertices' slope added to the waves'.
//
// The sea (W4b): surf where it shoals over a shelving bed, bands running
// in along the depth's contours and breaking into foam (still water's: none
// on water that runs).
//
// Caustics: where the sun's ray to a point on the bed came through the
// still surface, the waves' curvature there focuses (or spreads) the light
// as the bent rays' spread on the bed has it (one over the determinant of
// how the bed point moves with the surface point), the pattern fading as
// the bed deepens; laid over all of what is seen there (the sun's share of
// it is not known: the sun's share of the light from above, as a surface
// facing up would take it), where the sun reaches. (Averaged over the
// bed the pattern lightens it a little, a few hundredths at a few metres.)
//
// Layout: WaterPush, WaterVertex, WaterLook, WaterWave in src/gpu_layout.h;
// shading's extras as resolve.slang's (shading_extras.slang).
#include "common.slang"
#include "screen_trace.slang"
#include "shading_extras.slang"
#include "ground_heights.slang"
#include "voxel_gi.slang"

struct WaterPush {
    uint frame;
    uint frame_offset;
    uint data;
    uint vertices_offset;
    uint indices_offset;
    uint looks_offset;
    uint waves_offset;
    uint look_count;
    uint light;
    uint depth;
    uint wave_count;
    uint extras;
    uint extras_offset;
    uint extras_on;
    uint under_on;
    uint under_look;
    float under_level;
    float flow_clock;
    float surf_clock;
    float surf;
    uint swell_offset;
    uint swell_count;
    uint under_swell;
    uint sea_on;
    uint sea_radii_offset;
    uint sea_rings;
    float sea_level;
    uint sea_look;
    float whitecaps;
    float whitecap_z;
    float rain;
    float rain_clock;
};
ConstantBuffer<WaterPush> push : register(b0);

static const float k_water_f0 = 0.02;        // reflectance seen straight down (n 1.33)
static const float k_scatter_per_turbidity = 1.5; // metres^-1 of scattering at turbidity 1
static const float k_refraction_reach = 4.0; // metres through the water the bend is worked out over, at most
static const uint k_look_bytes = 64u;          // gpu::WaterLook's size
static const float k_foam_depth = 0.6;       // metres of water at which shore foam fades out entirely (faint past about 0.4 m, in its biggest lumps)
static const float k_foam_still_depth = 0.2; // the same on a lake or river (no sea's surf to churn it): a thin line, not a band
// Aerated water: running white water and a fall's face are full of air: what is not froth there is pale and lit
// through, never the deep's dark colour (the gaps between the froth read as dark green blotches on a fall).
static const float k_face_period = 32.0;    // metres fallen down a fall's face over which its froth's pattern runs on (two phases; divides the 4096 m wrap)
static const float k_face_fall_least = 4.0; // m/s its froth falls down a face, at least
static const float k_face_fall_most = 12.0; // and at most (faster, the pattern moved more than a cell a frame and strobed)
static const float k_aerated = 0.85;        // how much of the deep's colour gives way to it, at most
static const float k_aerated_light = 0.78;  // of the froth's light it gives back (at 0.55 the gaps read as grey smudges on the white: PC water_sandbox4)
static const float k_foam_albedo = 0.8;

// The northern lights as the water has them: veiled by the high clouds' amount (they are not mirrored themselves).
float3 aurora_mirrored(Sky s, float3 dir) { return aurora_seen(s, dir) * (1.0 - 0.6 * saturate(s.high_clouds)); }

// The sky the water mirrors, with its clouds: the clear sky's light that way (`clear`: the sky view's, which has
// no cloud in it) towards the cloud's own grey, by how much of the sky the clouds cover; the grey as bright as
// the sky's light from overhead (`overhead`: the ambient table's, which has the deck in it). Without it the
// sea under an overcast mirrored a clear blue sky: navy water under a grey sky (PC water_light1).
float3 clouded_sky(Sky s, float3 clear, float3 overhead) {
    const float clouded = (s.flags & 1u) != 0u ? saturate(s.cloud_cover) : 0.0;
    // (By night the table is the night sky's flat light, and the clouds drawn are k_night_glow_clouded of it.)
    const float grey = dot(overhead, float3(0.2126, 0.7152, 0.0722)) * lerp(1.0, k_night_glow_clouded, sky_night(s));
    return dusty(s, lerp(clear, float3(grey, grey, grey), clouded), dust_overhead(s));
}
// The water's edge: its surface (mirror, glint, foam) fades into the bed over the last few centimetres, the
// line lapping in and out, so it is no hard line along the ground's triangles (PC 12-17: "stylized" edges).
static const float k_edge_depth = 0.08;     // metres of water over which the surface comes in
static const float k_lap_period = 6.0;      // seconds a lap in and out
static const float k_lap = 0.7;             // how far it laps: the edge's depth from (1 - k_lap) to (1 + k_lap) times
static const float k_run_out = 0.13;        // metres of water a river's white water leaves dry here and there along its banks
static const float k_run_out_soft = 0.04;   // and over how many it comes in
static const float k_run_out_side = 0.5;    // and how many a metre in from its banks counts as, however deep it is there
// Ice (the sky's Sky::ice): still water freezes over out from the shallows.
static const float k_ice_reach = 1.5;          // metres deep the ice has reached at half frozen (Sky::ice 0.5)
static const float k_ice_still = 0.8;          // metres a second: running water this fast stays open
static const float k_ice_f0 = 0.018;           // reflectance seen straight down (n 1.31)
static const float3 k_ice_albedo = float3(0.07, 0.09, 0.11); // clear ice over dark water (most light lost into it: black ice)
static const float3 k_ice_snow = float3(0.88, 0.91, 0.97);   // snow lying on it (as on the ground)
static const float k_ice_sky = 0.85;        // share of the open sky's light it sees in its hollow
static const float k_ice_banks = 0.15;      // share of the sun's light on snowed banks they give back to it
// Sea ice (Sky::sea_ice): floes read out of a pattern (src/sea_ice.h: these are its sizes).
static const float k_floe_tile = 256.0;      // metres the floes repeat over
static const float k_floe_edge = 16.0;       // metres from a wide floe's edge the pattern tells apart
static const float k_block_edge = 6.0;       // from a middling one's
static const float k_cake_tile = 32.0;       // metres the pancakes and the drifts repeat over
static const float k_floe_shore = 4.0;       // metres deep the ice fast to the shore thins out over (e-folding)
static const float3 k_floe_albedo = float3(0.26, 0.36, 0.41); // bare sea ice (thick enough to hide the water)
static const float3 k_slush_albedo = float3(0.34, 0.41, 0.46); // the wet grease ice between the floes
static const float3 k_floe_foot = float3(0.12, 0.30, 0.33);    // a floe's foot seen through the water beside it
// Sea smoke (Sky::sea_smoke): wisps off open water in a hard frost.
static const float k_smoke_top = 3.0;        // metres it stands over the water
static const float k_smoke_thick = 0.05;     // what it hides a metre, where thickest
static const float k_smoke_most = 0.75;      // the most it hides of the water
static const float k_smoke_period = 16.0;    // seconds a wisp lives, carried on the wind (a whole number of times into the sky's clock)
static const uint k_smoke_lives = 224u;      // that many: 3584 s of them
static const float k_caustic_fade = 10.0;    // metres of depth over which caustics blur away (e-folding)
static const float k_caustic_ripples = 3.0;  // the waves' curvature taken this many times: they stand for many finer ripples, which focus more
static const float k_empty_bend_full = 0.99756; // cos 4 degrees: the cone starts where the mirrored view saw nothing (ps_main)
static const float k_empty_bend_none = 0.99027; // cos 8 degrees: from here on it starts at the surface again
static const float k_water_cone = 0.05;      // the voxel cone's width (tangent) for the mirror (trace_reflection widens it to a sixth of its distance)
static const float k_mirror_swell = 8.0; // metres off its plane a sea still leaves the voxel cone out, where it has the mirrored view (none from twice that)
static const float k_traced_from = 0.025;   // the mirror's share of a pixel under which the screen's ray and the voxel cone are not traced (whole by twice it)
static const uint k_seen_step = 8;           // one water pixel in this many each way is counted (Renderer::water_seen)
// RenderSettings::water_parts_off's bits (render::k_water_part_*): the parts of a water pixel's shading left out, to measure them.
static const uint k_off_obstacles = 1u;   // what stands in the water parting it
static const uint k_off_waves = 2u;       // the made-up waves' normal
static const uint k_off_chop = 4u;        // the chop's slopes
static const uint k_off_shadows = 8u;     // the sun's shadows and the clouds' on it
static const uint k_off_caustics = 16u;   // the light the waves gather on the bed
static const uint k_off_glow = 32u;       // the water's own colour
static const uint k_off_froth = 64u;      // the shore's and white water's lumps of froth
static const uint k_off_whitecaps = 128u; // the foam the chop laid
static const uint k_off_sky = 256u;       // the sky in the mirror (the flat hemisphere's light in its place)
static const uint k_off_lamps = 512u;     // the lamps' highlights
static const uint k_off_air = 1024u;      // the air and dust in front of it
                                          // (2048: ps_over's draw, which only costs less)
static const float k_mirror_margin = 0.005;    // mirror.h's: the mirrored view's plane that far under the water's
static const float k_planar_ray_least = 1.0;  // metres: the nearest the mirrored view's image is looked up along the ray
static const float k_planar_ray_sky = 400.0;  // and the farthest (the sky, or what is that far)
static const float k_planar_ray = 20.0;      // metres along the mirror direction at which the mirrored view is looked up (what a wave's lean moves the image by)
static const float k_streak_still = 0.004;   // the tilt (radians, about) still water's unseen ripples smear its mirror by
static const float k_streak_lean = 0.6;      // and this much of the surface's own lean on top
static const float k_streak_most = 0.2;
static const float k_flow_period = 2.0;      // seconds running water carries its waves before they start again (water.h's k_water_flow_period)
static const float k_streak = 4.0;           // fast water's froth this many times as long (along the flow) as wide
static const float k_trail_streak = 3.0; // a fall's foam trail's lumps: this many times as long as wide
// A river's own place (water.h's k_water_course_*: metres down it, wrapped, and across it): its foam lines and
// standing waves are laid out along its course, so they follow its bends (a pattern stretched along the flow
// over the ground swung about the far origin wherever the flow turned).
static const float k_course_period = 512.0;  // metres down the river its place wraps at (every cell below divides it)
// Leaves and twigs afloat (litter_here): at most one to a square of this many metres (it goes a whole number of
// times into k_course_period and into k_weather_wrap).
static const float k_litter_cell = 0.64;
static const float k_litter_most = 1.0;      // of the squares hold one where they gather most, at a litter of 1 (half that on the whole)
static const float k_litter_wide = 63.25;     // metres wide: a wider river's place across is not known (water.h's k_water_course_across_most): none on it
static const float k_litter_still = 0.6;     // of as many on still water, in wide loose drifts
// Lily pads (lilies_here): at most one to a square of this many metres (a whole number of them in k_weather_wrap).
static const float k_lily_cell = 0.4;
static const float k_lily_covers = 0.4;      // of the water, where every square holds a pad
static const float4 k_lily_deep = float4(0.08, 0.3, 1.5, 2.2); // metres: they root from the first two on to the last two
// Glowing plankton: what white water gives off by night at its strongest (ten times what a full moon's light on foam
// gives back).
static const float3 k_plankton_glow = float3(0.004, 0.05, 0.085);
static const float k_spark_cell = 0.03125; // metres (a whole number of them where the place wraps): one of it at most to each square of this
static const float k_spark_turns = 4.0;   // a whole number: how often each flares over the surf's clock
static const float k_line_from = 0.5;        // m/s: no foam lines on slower water
static const float k_line_full = 2.0;        // m/s: as many as there are, from here
static const float k_line_rapids = 0.4;      // rapids this white have no foam lines of their own (fewer and fewer to there)
static const float k_line_share = 0.019;     // of a running river's surface under foam lines (about, foam_strand's mean
                                             // over a 400 x 40 m stretch; past where a line is seen, the river carries it evenly)
static const float k_stand_from = 2.5;       // m/s: standing waves on level water from here (in rapids always)
static const float k_stand_slope = 0.06;     // metres a metre: a standing wave's face, at most (0.3, on waves 4 and 8 m
                                             // long: each far face one flat pale slab across a 9 m stream, PC water_rivers2)
static const float k_stand_long = 2.0;       // metres: a standing wave's length at most (a river's are a few to its width)
static const float2 k_froth_cell = float2(2.0, 0.75);  // a river's froth on its course: its lumps, metres long and wide (and halves to an eighth;
                                                       // every cell's length along the course a power of two of a metre: course_noise wraps with it)
static const float2 k_froth_patch = float2(16.0, 4.0); // the patches they gather in
static const float2 k_course_warp = float2(2.5, 1.5);  // metres the froth's place is pushed about, along and across
static const float k_line_at = 0.86;         // the lace from which a pool's trail of foam is drawn
static const float2 k_strand_cell = float2(8.0, 1.0); // metres along and across the river: how its strands of foam wander
static const float k_strand_at = 0.82;       // of the way to their middle, where they begin
static const float k_line_width = 0.25;      // metres: about the widest a foam line is (past a pixel twice it: their even share)
static const float k_froth_share = 0.9;      // of a fast level river's patches under froth, by k_froth_full
static const float2 k_course_cells = float2(1.6, 3.7);  // metres across the river its foam's pattern repeats at (its two sizes)
static const float k_course_cells_bend = 0.3; // of the froth's bend (k_course_warp) that its cells are bent by
static const float k_froth_lace = 0.48;       // the lace's mean, near
static const float k_froth_far = 0.83;        // times its share to the 1.5: a river's mean white, far off
static const float k_froth_milk = 0.3;        // the white of the water between the strands of foam
static const float k_foam_bank_depth = 0.45;  // k_foam_still_depth beside a river that runs k_foam_bank_run faster than 1 m/s
static const float k_foam_bank_slope = 0.4;   // metres a metre: on a gentler bed the shore's foam ends in shallower water
static const float k_foam_bank_least = 0.3;   // of its depth, on a level bed
static const float k_foam_bank_run = 3.0;
static const float k_froth_full = 6.0;       // m/s (from 2)
static const float2 k_stand_patch = float2(8.0, 3.0); // metres: the trains of standing waves, long and wide
static const float k_stand_bow = 0.7;        // of a wave's length its crest bows by
static const float k_run_rough = 4.0;        // m/s at which running water is as rough as it gets of itself (rapids roughen it more)
static const float k_slope_most = 10.0;      // a vertex's slope: snorm16 of this (water.h's k_water_slope_most)
static const float k_surf_period = 6.0;      // seconds between waves running in (water.h's k_water_surf_period)
static const float k_surf_depth = 1.8;       // metres of water over the bed from which the surf breaks (1.2 times k_break_depth)
static const float k_surf_spacing = 0.8;     // metres of depth between one wave's crest and the next as they run in
static const float k_break_depth = 1.5;      // breaking: from 1.8 m of depth (a fifth at 1.5 m), all of it from 0.3 m
static const float k_surf_shelving = 0.01;   // metres the bed falls a metre at which the surf is whole (a level bed: none)
static const float k_surf_edge = 0.5;        // a bed falling more than this a metre (twice it: none) is an edge, not a shore
static const float k_surf_still = 0.3;       // metres a second the water runs at which no surf runs in (a river's: none; half at half)
static const uint k_swell_bit = 0x80000000u; // a vertex's look's top bit: it rides the swell (water.h's k_water_swell_bit)
static const uint k_look_mask = 0x1ffu;      // a vertex's look's index (water.h's k_water_look_mask)
static const uint k_fall_bit = 0x40000000u;  // a waterfall's sheet (water.h's k_water_fall_*): its share across in bits 9 to 12, its time fallen in 13 to 29
// A waterfall's sheet (thrown off its lip in an arc: the editor's WaterMeshes). The water leaves the lip whole
// and glassy, and breaks up as it falls: into strands and veils with the rock showing between them, its edges
// ragged, never one flat sheet with straight sides (real falls against PC water_sandbox4). The pattern is the
// water's own: each strand keeps its place across the fall and its moment of leaving the lip, so it falls
// with the water, drawn out as that speeds up, with nothing sliding over the face.
static const float k_drop_speed = 512.0 / (28.0 * 6.0); // m/s a river's white runs down its steps (k_course_period in 28 of k_surf_period)
static const float k_drop_white = 0.6;       // how readily it breaks to white there
static const float k_drop_mean = 0.65;       // and how much of it is, on the whole
static const float k_sheet_glassy = 0.12;    // seconds fallen before it starts to break up
static const float k_sheet_break = 0.55;     // seconds more over which it breaks up wholly
static const float k_sheet_thin = 0.3;       // of it left covering at the foot of a slow river's fall
static const float k_sheet_full = 0.92;      // and of a fast one's (k_sheet_fast metres a second at the lip)
static const float k_sheet_fast = 6.0;
static const float k_strand_across = 0.35;   // metres across a strand
static const int k_strand_rows = 7;          // strands one after another in k_surf_period (each about 0.9 s of falling water)
static const float k_clump_across = 1.1;     // metres across the clumps that gather and part the strands
static const int k_clump_rows = 13;          // the same (0.45 s)
static const float k_sheet_ragged = 0.3;     // of its width its broken edges draw in, at most (k_sheet_ragged_most metres)
static const float k_sheet_ragged_most = 1.2;
static const float k_sheet_rock = 1.2;       // metres a metre it slopes running down rock, at most (twice it: all in the air)
static const float k_sheet_on_rock = 0.94;   // of it left covering where it runs down rock
static const float k_sheet_thick = 0.4;      // metres of water it is at the lip (a quarter of it broken up)
static const float k_swell_mesh = 0.03;      // the sea's mesh: its triangles about this share of their distance across (water.h's k_sea_*)
static const uint k_sea_segments = 256;      // round each of the sea's rings (water.h's k_sea_segments)
static const float k_swell_reach = 2000.0;   // metres out the sea's mesh is fine; the swell fades out over the last quarter

// The sea's swell at camera-relative `xz` (its height over the still
// level, and its slope), times `scale` (the sea's waves). Each wave fades
// out where it is too short for the mesh there to follow (under 6 of its
// triangles a wave: none under 3), and all of it by k_swell_reach (past
// it the mesh is coarse); physics floats bodies on the whole of it.
struct SwellHere {
    float height;
    float2 slope;
};
SwellHere swell_at(float2 xz, float scale) {
    SwellHere h;
    h.height = 0.0;
    h.slope = float2(0.0, 0.0);
    if (push.swell_count == 0u || !(scale > 0.0)) {
        return h;
    }
    ByteAddressBuffer b = read_buffer(push.data);
    const float r = length(xz);
    const float spacing = max(k_swell_mesh * r, 0.1);
    const float far = saturate((k_swell_reach - r) / (0.25 * k_swell_reach));
    [loop]
    for (uint i = 0; i < push.swell_count; ++i) {
        const uint at = push.swell_offset + i * 32u;
        const float4 w = asfloat(b.Load4(at));
        const float phase = asfloat(b.Load(at + 16u));
        const float2 dir = w.xy;
        const float k = w.z;
        const float seen = saturate(6.2831853 / max(k, 1e-6) / (3.0 * spacing) - 1.0) * far;
        const float a = w.w * seen * scale;
        const float theta = k * dot(dir, xz) + phase;
        h.height += a * sin(theta);
        h.slope += dir * (a * k * cos(theta));
    }
    return h;
}

// The giant waves (gpu::GiantWave, right after the swell's; world::giant_wave_at, which physics floats what is in them
// by: keep in step). What one does at camera-relative `xz`, a place on the sea as it would lie without it: the water there
// is lifted and pushed on down `dir`. `triangle`: how wide the sea's triangles are there: it is never narrower than two.
static const uint k_giants_after = 256u; // bytes of swell before them (k_swell_waves of 32)
static const float k_giant_peel = 0.25;
static const float k_giant_front = 0.1;
static const float k_giant_back = 0.2;
static const float k_giant_lean = 0.93;
static const float k_giant_trough = 0.1;
static const float k_giant_throw = 1.3;  // of its height, how far out its lip is thrown by the time it lands
static const float k_giant_window = 0.14; // of its length: how far ahead of its crest the sea's corners make its lip
struct GiantHere {
    bool on;
    float2 dir;
    float2 move;    // metres down `dir`, and up
    float along;    // its rise a metre down `dir`, where the water now is
    float ahead;    // metres `xz` is down `dir` from its crest's middle
    float tall;     // how high its crest stands here
    float front;    // how broad its front and its back are
    float back;
    float side;     // 1 in its middle to 0 at its ends
    float lean;     // how far on its crest is pushed
    float thrown;   // its lip: 0 as it starts out to 1 as it lands
    float broken;   // how much of it is white water
    float standing; // 0 rising to 1 about to break
    float whole;    // metres from its foot to its back
    float across;   // metres along its crest from its middle
    float high;     // its crest's height at the most
    float clock;    // seconds it has been there
};
// The water drawn over the seas tested against them (a giant wave, or a high tide, stands before it), brought this much
// nearer: a river's mouth lies on the sea, the same place summed another way. (Its `sea_look`: no sea's look is its.)
static const float k_by_depth = 1.01;
bool by_depth() { return push.sea_on == 0u && push.sea_look == 1u; }
uint giant_count() { return read_buffer(push.data).Load(push.swell_offset + k_giants_after); }
GiantHere giant_at(uint which, float2 xz, float triangle) {
    ByteAddressBuffer b = read_buffer(push.data);
    const uint at = push.swell_offset + k_giants_after + 16u + which * 48u;
    const float4 place = asfloat(b.Load4(at));
    const float4 size = asfloat(b.Load4(at + 16u)); // height, length, half its width, its progress
    const float falls = asfloat(b.Load(at + 32u));
    GiantHere h;
    h.on = false;
    h.dir = place.zw;
    h.whole = size.y;
    h.move = float2(0.0, 0.0);
    h.along = 0.0;
    const float2 off = xz - place.xy;
    h.ahead = dot(off, h.dir);
    const float u = dot(off, float2(-h.dir.y, h.dir.x)) / size.z;
    h.across = u * size.z;
    h.high = size.x;
    h.clock = asfloat(b.Load(at + 36u));
    h.tall = h.front = h.back = h.side = h.lean = h.thrown = h.broken = h.standing = 0.0;
    if (abs(u) >= 1.0 || abs(h.ahead) > size.y) {
        return h; // (most of the sea: out before the rest is worked out)
    }
    h.side = saturate(1.0 - u * u);
    h.side *= h.side;
    const float p = size.w - k_giant_peel * u * u - 0.03 * sin(9.0 * u) - 0.015 * sin(23.0 * u);
    h.standing = smoothstep(-0.6, 0.0, p);
    h.thrown = saturate(p / falls);
    h.broken = smoothstep(0.6 * falls, falls, p) * h.side;
    h.tall = size.x * h.side * smoothstep(-1.0, -0.2, p) * (1.0 - 0.55 * smoothstep(falls, falls + 0.3, p)) * (1.0 - smoothstep(0.55, 1.0, size.w)) *
             saturate((k_swell_reach - length(xz)) / (0.25 * k_swell_reach));
    h.front = max(k_giant_front * size.y, 2.0 * triangle);
    h.back = max(k_giant_back * size.y, h.front);
    h.lean = k_giant_lean * h.standing * 1.166 * h.side * k_giant_front * size.y;
    if (h.tall < 1e-3) {
        return h;
    }
    h.on = true;
    const float wide = h.ahead > 0.0 ? h.front : h.back;
    const float bell = exp(-(h.ahead * h.ahead) / (wide * wide));
    const float rise = -2.0 * h.ahead / (wide * wide) * bell;
    const float drawn = (h.ahead - 2.6 * h.front) / (1.2 * h.front);
    const float trough = k_giant_trough * exp(-drawn * drawn);
    h.move = float2(h.lean * bell, h.tall * (bell - trough));
    h.along = clamp(h.tall * (rise + 2.0 * drawn / (1.2 * h.front) * trough) / max(1.0 + h.lean * rise, 0.05), -6.0, 6.0);
    return h;
}
// Its white water stands and tumbles in lumps (metres, up and down): over its front and crest, the bigger the higher it is.
// (Each fades out before `spacing`, the triangle's or the pixel's, is too wide to show it: else they boil as the view moves.)
float giant_lumps(GiantHere h, float ahead, float across, float spacing) {
    const float where = saturate(1.6 - abs(ahead / h.front - 0.6) * 0.8);
    if (!(h.broken * where > 0.0)) {
        return 0.0;
    }
    // (Their size and place by the height it had, not what is left: they would slide along it as it sinks.)
    const float size = clamp(0.3 * h.high, 1.0, 6.0);
    const float coarse = saturate(size / (2.0 * spacing) - 1.0), fine = saturate(0.4 * size / (2.0 * spacing) - 1.0);
    if (coarse <= 0.0) {
        return 0.0;
    }
    const float2 at = float2(across, ahead + 0.35 * h.high * sin(across / (2.3 * size)));
    const float rolled = 1.5 * h.clock;
    float lumps = (weather_noise(at + float2(0.0, rolled), size, 97u) - 0.5) * coarse;
    if (fine > 0.0) {
        lumps += (0.5 * weather_noise(at - float2(rolled, 0.0), 0.4 * size, 98u) - 0.25) * fine;
    }
    return lumps * 0.3 * h.tall * h.broken * where;
}
// How high they stand over camera-relative `xz` where the surface now is (none pushed on: looked for).
float giants_over(float2 xz) {
    float over = 0.0;
    const uint count = giant_count();
    for (uint i = 0u; i < count; ++i) {
        GiantHere h = giant_at(i, xz, 0.0);
        if (!h.on) {
            continue;
        }
        float low = -h.lean, high = 0.0;
        for (uint k = 0u; k < 8u; ++k) {
            const float middle = 0.5 * (low + high);
            const float s = h.ahead + middle;
            const float wide = s > 0.0 ? h.front : h.back;
            if (middle + h.lean * exp(-(s * s) / (wide * wide)) < 0.0) {
                low = middle;
            } else {
                high = middle;
            }
        }
        over += giant_at(i, xz + h.dir * (0.5 * (low + high)), 0.0).move.y;
    }
    return over;
}

// The camera's water's surface over camera-relative `xz` (camera-relative
// height): its level, risen or fallen with the swell where it rides it.
float under_level_at(float2 xz) {
    float level = push.under_level;
    if (push.under_swell != 0u) {
        ByteAddressBuffer b = read_buffer(push.data);
        const uint at = push.looks_offset + min(push.under_look, push.look_count - 1u) * k_look_bytes;
        level += swell_at(xz, asfloat(b.Load(at + 28u))).height + giants_over(xz);
    }
    return level;
}

[shader("vertex")]
float4 vs_copy(uint vertex_id : SV_VertexID) : SV_Position {
    const float2 p = float2(vertex_id == 1 ? 3.0 : -1.0, vertex_id == 2 ? 3.0 : -1.0);
    return float4(p, 0.0, 1.0);
}

// Camera-relative world to clip (Frame::view_proj: columns).
float4 to_clip(Frame f, float3 p) {
    return f.view_proj[0] * p.x + f.view_proj[1] * p.y + f.view_proj[2] * p.z + f.view_proj[3];
}

// --- The sea's bed ---
//
// The ground's heights under the sea (gpu::WaterBed, right before the swell in the water's upload: the
// foliage's ground tiles, read as foliage.slang's ground_at reads them), within k_bed_reach of the camera.
// Over shallows the swell dies away (`shoaling`): real swell slows, shortens and breaks as the bed comes up,
// and a swell that keeps its height there rises through the beach and stands in the land.
static const uint k_bed_bytes = 48u;       // gpu::WaterBed
static const float k_bed_reach = 192.0;    // renderer.h's k_water_bed_reach; faded out over its last third
static const float k_shoal_depth = 2.5;    // metres of water, times the sea's waves, under which the swell dies away
static const float k_shoal_rise = 0.3;     // how much higher the swell stands as it starts to feel the bed

// The sea's chop (world/chop.h, FrameInput::water_chop): the wind's shorter waves as three squares of
// samples that repeat, each a band of wave lengths; `move` how far the water there is moved (along x, up,
// along z; and x's move's slope along z), `lean` the height's slopes (x, z) and the moves' own (x's along
// x, z's along z: under 0 where the surface is drawn together). Right before the bed in the upload.
static const uint k_chop_bytes = 176u;      // gpu::WaterChop
static const float k_chop_samples = 128.0; // a side (renderer.h's k_water_chop_size)
static const float k_foam_pictures_samples = 512.0; // the foam's pictures' side (renderer.cpp's k_foam_pictures_size)
static const float k_chop_mesh = 5.0;      // of the mesh's triangles across a cascade's middling wave for it to move the mesh (half that: not at all)
static const float3 k_chop_middling = float3(0.09, 0.075, 0.075); // each cascade's middling wave, of its tile
static const float k_peak_glow = 0.1;      // of the sun's light a wave's peak passes on to the eye, looking straight toward the sun
static const float k_peak_water = 1.5;     // metres of water that light crossed
static const float k_peak_slope = 0.3;     // a face leaning this much toward the eye glows in full
static const float k_chop_rough = 0.5;     // of the slopes a pixel cannot show, as its reflection's tilt (one way of the two)
static const float k_lip_far = 88.0;       // metres from the camera past which no lip is drawn (water.h's k_water_lip_reach)
static const float k_ripple_still = 0.05;   // still water's ripples' slopes (root mean square) at waves 1
static const float k_ripple_run = 0.12;    // and water's running at k_ripple_full m/s or more
static const float k_ripple_full = 3.0;
static const float k_ripple_turn = 0.93;   // radians the still water's second reading of each field is turned by
static const float k_ripple_left = 0.4;    // what is left of the made-up waves under the ripples
static const float k_chop_ripples = 0.3;   // what is left of the made-up ripples under the chop (they stand for what is finer than its samples)
struct WaterChop {
    uint3 move;
    uint3 lean;
    float3 tile;
    float3 at_x;
    float3 at_z;
    uint on;            // bit 1: the chop's fields, bit 2: the ripples', bit 4: the foam's pattern, bit 8: the sea ice's,
                        // bit 16: the pattern is the foam's pictures (x a sea's lace, y the body, z a river's white water)
    uint2 ripple;       // the ripples' slopes (world/chop.h's chop_ripples)
    float2 ripple_tile;
    float2 ripple_at_x;
    float2 ripple_at_z;
    uint foam;          // the foam's pattern (renderer.cpp's foam_pattern): lace, body, coarse lace; `on` bit 4
    float foam_tile;
    uint2 sea_ice;      // the sea ice's floes, its pancakes and drifts (src/sea_ice.h); `on` bit 8
    uint2 wake;         // the waves of what moves in the water (world/wake_field.h), finer and coarser; `on` bit 32
    float2 wake_side;
    float2 wake_at_x;
    float2 wake_at_z;
    float2 wake_centre; // the squares' middle, camera-relative
    float shafts;       // under water: how strong the sun's shafts are, and how many specks drift (RenderSettings)
    float specks;
    float line;         // the waterline across the lens (ps_line): how broad (RenderSettings::water_line)
    uint shaft_beams;   // where the shafts' beams are, bytes into the water's data (0: none)
};
WaterChop load_chop() {
    ByteAddressBuffer b = read_buffer(push.data);
    const uint at = push.swell_offset - k_bed_bytes - k_chop_bytes;
    WaterChop c;
    c.move = b.Load3(at);
    c.lean = b.Load3(at + 12u);
    c.tile = asfloat(b.Load3(at + 24u));
    c.at_x = asfloat(b.Load3(at + 36u));
    c.at_z = asfloat(b.Load3(at + 48u));
    c.on = b.Load(at + 60u);
    c.ripple = b.Load2(at + 64u);
    c.ripple_tile = asfloat(b.Load2(at + 72u));
    c.ripple_at_x = asfloat(b.Load2(at + 80u));
    c.ripple_at_z = asfloat(b.Load2(at + 88u));
    c.foam = b.Load(at + 96u);
    c.foam_tile = asfloat(b.Load(at + 100u));
    c.sea_ice = b.Load2(at + 104u);
    c.wake = b.Load2(at + 112u);
    c.wake_side = asfloat(b.Load2(at + 120u));
    c.wake_at_x = asfloat(b.Load2(at + 128u));
    c.wake_at_z = asfloat(b.Load2(at + 136u));
    c.wake_centre = asfloat(b.Load2(at + 144u));
    c.shafts = asfloat(b.Load(at + 152u));
    c.specks = asfloat(b.Load(at + 156u));
    c.line = asfloat(b.Load(at + 160u));
    const uint beams = b.Load(at + 164u);
    c.shaft_beams = beams != 0u ? at + beams : 0u;
    return c;
}
float2 chop_uv(WaterChop c, uint k, float2 xz) {
    // (Sample i stands at i samples along, as world::Chop::height reads them: a texel's middle is half a sample on.)
    return (xz + float2(c.at_x[k], c.at_z[k])) / c.tile[k] + 0.5 / k_chop_samples;
}
// How far the water at camera-relative `xz` is moved (the mesh's corners, `spacing` metres apart there):
// a cascade whose waves the mesh cannot follow is left to the shading.
float3 chop_move(WaterChop c, float2 xz, float spacing) {
    float3 sum = float3(0.0, 0.0, 0.0);
    SamplerState wrap = get_sampler(k_sampler_linear_wrap);
    [unroll]
    for (uint k = 0u; k < 3u; ++k) {
        const float seen = saturate(2.0 * k_chop_middling[k] * c.tile[k] / (k_chop_mesh * spacing) - 1.0);
        if (seen > 0.0) {
            Texture2D<float4> t = read_texture(c.move[k]);
            // (The level whose samples are as far apart as the mesh's corners: nothing finer wobbles them.)
            const float level = max(log2(spacing * k_chop_samples / c.tile[k]), 0.0);
            sum += t.SampleLevel(wrap, chop_uv(c, k, xz), level).xyz * seen;
        }
    }
    return sum;
}
// The chop's surface at `xz` for a pixel `footprint` metres across: its slopes, the foam lying there (0 to 1:
// laid where its waves folded and broke, fading since; world/chop.h), and how rough what the pixel cannot
// show of it is (the slopes averaged away, as a tilt: each cascade's own steepness, by how much of it the
// level read has lost).
struct ChopHere {
    float2 slope;
    float rough;
    float pinch; // how far the moves draw the surface apart there (under 0: together, a crest)
};
ChopHere chop_at(WaterChop c, float2 xz, float footprint) {
    ChopHere h;
    h.slope = float2(0.0, 0.0);
    float pinch = 0.0;
    float lost = 0.0;
    SamplerState wrap = get_sampler(k_sampler_linear_wrap);
    [unroll]
    for (uint k = 0u; k < 3u; ++k) {
        const float level = clamp(log2(max(footprint, 1e-4) * k_chop_samples / c.tile[k]), 0.0, 7.0);
        const float2 uv = chop_uv(c, k, xz);
        Texture2D<float4> lean = read_texture(c.lean[k]);
        const float4 l = lean.SampleLevel(wrap, uv, level);
        h.slope += l.xy;
        pinch += l.z;
        // (Each level up loses about a third of the cascade's slopes: by the fifth they are all roughness.)
        const float gone = l.w * saturate(level / 5.0);
        lost += gone * gone;
    }
    h.rough = k_chop_rough * sqrt(lost);
    h.pinch = pinch;
    // Where the water is drawn together its slopes steepen with it.
    h.slope /= clamp(1.0 + 0.5 * pinch, 0.5, 1.5);
    return h;
}

// One of the ripples' fields at a place in it (metres), a pixel `footprint` wide: its slopes, of a root
// mean square of one (far off they average away with the levels).
float2 ripple_read(WaterChop c, uint r, float2 place, float footprint) {
    Texture2D<float4> field = read_texture(c.ripple[r]);
    const float level = clamp(log2(max(footprint, 1e-4) * k_chop_samples / c.ripple_tile[r]), 0.0, 7.0);
    const float4 l = field.SampleLevel(get_sampler(k_sampler_linear_wrap), place / c.ripple_tile[r] + 0.5 / k_chop_samples, level);
    return l.xy / max(l.w, 1e-4);
}
// The foam's pattern at `place` (metres, the world's), a pixel `footprint` wide: its lace (x: bright along the
// walls of a froth's cells, read at two sizes, the larger turned so the two never line up) and its body's
// shade (y). Far off the pattern's smaller levels are its mean. Only where `c.on` has bit 4.
float2 foam_cells(WaterChop c, float2 place, float footprint) {
    Texture2D<float4> cells = read_texture(c.foam);
    SamplerState wrap = get_sampler(k_sampler_linear_wrap);
    // (The larger read: turned 35 degrees and 2.7 times the size, by whole turns over the place's wrap, so it
    // has no seam where the place wraps; its level that much finer, clamped on its own so it too reaches
    // the pattern's mean far off.)
    const bool pictures = (c.on & 16u) != 0u;
    const float last = pictures ? 9.0 : 7.0;
    const float raw = log2(max(footprint, 1e-4) * (pictures ? k_foam_pictures_samples : k_chop_samples) / c.foam_tile);
    const float2 q = place / k_weather_wrap;
    const float2 turned = float2(q.x * 311.0 - q.y * 218.0, q.x * 218.0 + q.y * 311.0);
    const float3 fine = cells.SampleLevel(wrap, place / c.foam_tile, clamp(raw, 0.0, last)).xyz;
    const float3 wide = cells.SampleLevel(wrap, turned, clamp(raw - 1.431, 0.0, last)).xyz;
    if (pictures) {
        // (A picture of a sea's lace, read at the two sizes: its strands are foam's own, bubbles and all, where the
        // pattern's net of cells read as a honeycomb. No coarse lace of its own: z is the rivers' picture.)
        return float2(max(fine.x, wide.x), fine.y * (0.75 + 0.25 * wide.y));
    }
    return float2(max(max(fine.x, 0.8 * fine.z), max(wide.x, wide.z)), fine.y * (0.75 + 0.25 * wide.y));
}

// The waves of what moves in the water at `xz` (camera-relative), a pixel `footprint` wide: their slope (x, y)
// and the foam it churned up (z, 0 to 1). The finer square's and the coarser's added (each holds the lengths the
// other leaves out), each fading out before its edge.
static const float k_wake_samples = 256.0;
static const float k_wake_steep = 0.6; // their slope never quite reaches this
float3 wake_at(WaterChop c, float2 xz, float footprint) {
    const float2 off = abs(xz - c.wake_centre);
    const float2 in_square = saturate((0.5 - max(off.x, off.y) / c.wake_side) / 0.12);
    float3 sum = float3(0.0, 0.0, 0.0);
    if (in_square.y <= 0.0) {
        return sum;
    }
    float2 foam = float2(0.0, 0.0);
    [unroll]
    for (uint s = 0u; s < 2u; ++s) {
        [branch] if (in_square[s] > 0.0) {
            Texture2D<float4> field = read_texture(c.wake[s]);
            const float level = clamp(log2(max(footprint, 1e-4) * k_wake_samples / c.wake_side[s]), 0.0, 8.0);
            const float2 uv = (xz + float2(c.wake_at_x[s], c.wake_at_z[s])) / c.wake_side[s] + 0.5 / k_wake_samples;
            const float4 w = field.SampleLevel(get_sampler(k_sampler_linear_wrap), uv, level);
            sum.xy += w.xy * in_square[s];
            foam[s] = w.z;
        }
    }
    // (The finer square's where it is: the coarser's, wider than what laid it, put a flat rim round it.)
    sum.z = lerp(foam.y * in_square.y, foam.x, in_square.x);
    sum.xy /= sqrt(1.0 + dot(sum.xy, sum.xy) / (k_wake_steep * k_wake_steep));
    return sum;
}

// How bright glowing plankton is at the world's `at` in water stirred by `lights` (0 to 1), a pixel `footprint` wide:
// it lies in clouds, here thick, there none, and close by many a one is seen as a spark of its own that flares and dies.
// (The clouds' cells lie turned to one another, in whole numbers, which keeps them the same where the place wraps: all
// three along the axes showed as squares.)
float plankton_lit(float2 at, float lights, float footprint) {
    const float far = saturate(footprint / 0.6);
    float cloud = 0.5;
    if (far < 1.0) {
        const float thick = 0.5 * weather_noise(at, 1.0, 131u) + 0.3 * weather_noise(float2(2.0 * at.x - at.y, at.x + 2.0 * at.y), 1.0, 137u) +
                            0.2 * weather_noise(float2(3.0 * at.x - 2.0 * at.y, 2.0 * at.x + 3.0 * at.y), 0.5, 139u);
        cloud = lerp(smoothstep(0.30, 0.74, thick), 0.45, far);
    }
    const float haze = lights * lights * (3.0 - 2.0 * lights) * cloud;
    // (Only while a spark is wider than a pixel: smaller ones would shimmer.)
    const float near = saturate(2.0 - footprint / (0.3 * k_spark_cell));
    float spark = 0.0;
    if (near > 0.0) {
        const float2 g = at / k_spark_cell;
        const int2 cell = int2(floor(g)) & int(k_weather_wrap / k_spark_cell - 1.0); // (the place wraps)
        uint3 key = uint3(uint(cell.x), uint(cell.y), 149u);
        // Each flares at once and fades over a third of its turn; another place, and another chance, each turn.
        const float time = push.surf_clock * k_spark_turns / k_surf_period + weather_unit(key);
        const float turn = frac(time);
        key.z += 8u * ((uint(floor(time)) & (uint(k_spark_turns) - 1u)) + 1u);
        const float2 middle = 0.2 + 0.6 * float2(weather_unit(key + uint3(0u, 0u, 1u)), weather_unit(key + uint3(0u, 0u, 2u)));
        const float2 off = (g - floor(g) - middle) / 0.2;
        const float round = saturate(1.0 - dot(off, off));
        const float one = weather_unit(key + uint3(0u, 0u, 3u));
        const float flares = round * round * saturate(1.0 - 3.0 * turn) * saturate(turn * 20.0);
        const float strong = weather_unit(key + uint3(0u, 0u, 4u));
        // (The more where more of it is and the more it is stirred; few of them bright.)
        spark = flares * saturate((0.9 * lights * (0.3 + 1.4 * cloud) - one) * 10.0) * (0.3 + 1.7 * strong * strong * strong);
    }
    return haze * lerp(1.0, 0.7, near) + near * 12.0 * spark;
}

// The ripples on water that is no wind sea, at `xz` (camera-relative; `world` its place in the world, wrapped
// as the sky's) where it runs at `flow`: slopes (of a root mean square of about one: the caller's to scale)
// read from a real sea's (world/chop.h's chop_ripples), not made up of a few sines. Still water: each field
// slid one way a tile every turn of the surf's clock (so nothing jumps as it starts again; about the speed
// waves of their lengths run at), and again smaller, turned and slid the other way, so the two never repeat
// together within sight. Running water: carried down with the flow from two starts half a turn of the
// flow's clock apart, cross-faded, as flowing_normal's waves are; slow water is both, by its speed (so
// nothing stands still or jumps where a river slows into a lake).
float2 ripple_slope(WaterChop c, float2 xz, float2 world, float2 flow, float footprint) {
    const float speed = length(flow);
    const float running = smoothstep(0.0, 1.5, speed);
    const float2 share = float2(0.75, 0.65);
    float2 still = float2(0.0, 0.0);
    float2 carried = float2(0.0, 0.0);
    if (running < 1.0) {
        const float t = saturate(push.surf_clock / k_surf_period);
        // (Turned by k_ripple_turn and 0.73 the size: its slopes turned back and as much steeper.)
        const float2 turn = float2(cos(k_ripple_turn), sin(k_ripple_turn));
        const float2 turned = float2(turn.x * world.x + turn.y * world.y, turn.x * world.y - turn.y * world.x) / 0.73;
        [unroll]
        for (uint r = 0u; r < 2u; ++r) {
            const float2 slid = float2(t * c.ripple_tile[r], 0.0);
            const float2 a = ripple_read(c, r, xz + float2(c.ripple_at_x[r], c.ripple_at_z[r]) + slid, footprint);
            const float2 b = ripple_read(c, r, turned - slid, footprint / 0.73);
            still += (a + float2(turn.x * b.x - turn.y * b.y, turn.y * b.x + turn.x * b.y)) * (0.70710678 * share[r]);
        }
    }
    if (running > 0.0) {
        const float t0 = saturate(push.flow_clock / k_flow_period);
        const float t1 = frac(t0 + 0.5);
        const float w = abs(2.0 * t0 - 1.0);
        const float2 xz0 = xz - flow * ((t0 - 0.5) * k_flow_period);
        const float2 xz1 = xz - flow * ((t1 - 0.5) * k_flow_period) + float2(3.7, -2.3);
        [unroll]
        for (uint r = 0u; r < 2u; ++r) {
            const float2 at = float2(c.ripple_at_x[r], c.ripple_at_z[r]);
            carried += lerp(ripple_read(c, r, xz0 + at, footprint), ripple_read(c, r, xz1 + at, footprint), w) * share[r];
        }
        carried *= rsqrt(max((1.0 - w) * (1.0 - w) + w * w, 0.5));
    }
    return lerp(still, carried, running);
}

WaterBed load_bed() { return load_ground_heights(read_buffer(push.data), push.swell_offset - k_bed_bytes); }
// The ground's rise a metre over a wider span (k_bed_span samples either way, between the samples as the
// height is): the way to the shore and how the bed shelves, for the breakers. One cell's own rise jumps from
// cell to cell with every bump of the ground, and the waves' crests with it. False where a tile is not held.
static const int k_bed_span = 3;
bool bed_shelf(WaterBed w, float2 xz, out float2 rise) {
    const float2 g = (xz - w.corner) / w.spacing;
    const int2 l = int2(int(floor(g.x)), int(floor(g.y)));
    const float2 f = g - floor(g);
    rise = float2(0.0, 0.0);
    const int n = int(w.samples);
    const int2 t = int2(bed_floor_div(l.x, n), bed_floor_div(l.y, n));
    const int2 i = l - t * n;
    float x0, x1, x2, x3, z0, z1, z2, z3;
    if (i.x >= k_bed_span && i.y >= k_bed_span && i.x + k_bed_span + 1 < n && i.y + k_bed_span + 1 < n) {
        const uint block = bed_block(w, w.tile_x + t.x, w.tile_z + t.y);
        if (block == k_bed_empty) {
            return false;
        }
        ByteAddressBuffer pool = read_buffer(w.pool);
        const float2 lo_x = asfloat(pool.Load2(block + uint(i.y * n + i.x - k_bed_span) * 4u));
        const float2 hi_x = asfloat(pool.Load2(block + uint(i.y * n + i.x + k_bed_span) * 4u));
        x0 = lo_x.x;
        x1 = lo_x.y;
        x2 = hi_x.x;
        x3 = hi_x.y;
        z0 = asfloat(pool.Load(block + uint((i.y - k_bed_span) * n + i.x) * 4u));
        z1 = asfloat(pool.Load(block + uint((i.y - k_bed_span + 1) * n + i.x) * 4u));
        z2 = asfloat(pool.Load(block + uint((i.y + k_bed_span) * n + i.x) * 4u));
        z3 = asfloat(pool.Load(block + uint((i.y + k_bed_span + 1) * n + i.x) * 4u));
    } else if (!bed_sample(w, l + int2(-k_bed_span, 0), x0) || !bed_sample(w, l + int2(1 - k_bed_span, 0), x1) ||
               !bed_sample(w, l + int2(k_bed_span, 0), x2) || !bed_sample(w, l + int2(k_bed_span + 1, 0), x3) ||
               !bed_sample(w, l + int2(0, -k_bed_span), z0) || !bed_sample(w, l + int2(0, 1 - k_bed_span), z1) ||
               !bed_sample(w, l + int2(0, k_bed_span), z2) || !bed_sample(w, l + int2(0, k_bed_span + 1), z3)) {
        return false;
    }
    rise = float2(lerp(x2, x3, f.x) - lerp(x0, x1, f.x), lerp(z2, z3, f.y) - lerp(z0, z1, f.y)) / (2.0 * float(k_bed_span) * w.spacing);
    return true;
}
// How much of the waves that would break at `xz`, over ground at `ground` rising `shelves` a metre toward the shore,
// had water to come in over: 1 where the bed goes on falling out to sea, 0 where it is as high again within
// k_breaker_room. A river's channel cut through the shallows has steep sides, and breakers that go by the depth
// alone turned in at its mouth and stood in a thin white line up both of them (PC water_mouth2); no wave comes at
// them across a channel. (High at two places next to each other: a lone rock out there holds no sea back.)
static const float k_breaker_room[5] = { 10.5, 20.0, 32.5, 48.0, 66.0 }; // metres out (WaterSurf::k_room: keep in step)
// And nor do waves turn square about: where the bed rises across the way to the shore as a whole (the ground
// k_breaker_shore metres up the bed's own rise and down it, and to either side) more than k_breaker_turn times as
// steeply as that ground does, as down a river channel's side with open water past its other one, they die down (else
// their line turned a corner at the river's mouth and ran up beside it: PC water_mouth3, water_mouth4). Only the ground
// the waves run over counts, from where they start to rise up to the water's own level: a cliff or a rock standing at
// the side of a beach is no shore of theirs, nor is a hole out there. (Looked at along the bed's own rise, not along x
// and z: a steep beach's heights all end at those two, and its shore as a whole would face a corner of the compass.)
static const float k_breaker_shore = 48.0;              // metres (WaterSurf::k_shore)
static const float2 k_breaker_turn = float2(1.5, 3.0);  // all of them up to the first, none from the second (k_turn, the middle)
// How the ground rises `way`, over the looks either side there are (past the edge of what is known: from here on), or
// false with none.
bool breaker_rise(WaterBed w, float2 xz, float here, float level, float deepest, float2 way, out float rise) {
    float ahead, back;
    float2 unused;
    const bool on = bed_ground(w, xz + way * k_breaker_shore, ahead, unused);
    const bool under = bed_ground(w, xz - way * k_breaker_shore, back, unused);
    ahead = clamp(on ? ahead : here, level - deepest, level);
    back = clamp(under ? back : here, level - deepest, level);
    rise = (ahead - back) / (k_breaker_shore * (on && under ? 2.0 : 1.0));
    return on || under;
}
float breaker_turn(WaterBed w, float2 xz, float level, float ground, float deepest, float2 shoreward, float shelves) {
    float up;     // the shore as a whole: toward where the bed rises here
    float aside;  // and square to that
    if (!breaker_rise(w, xz, ground, level, deepest, shoreward, up) ||
        !breaker_rise(w, xz, ground, level, deepest, float2(-shoreward.y, shoreward.x), aside)) {
        return 1.0;
    }
    const float rises = max(length(float2(up, aside)), 1e-5);
    // (Rising away from that shore: all of it is across.)
    const float across = shelves * (up < 0.0 ? 1.0 : abs(aside) / rises);
    // (No way of its own, as on a bar or about a small island: no word on it.)
    return 1.0 - smoothstep(k_breaker_turn.x, k_breaker_turn.y, across / rises) * smoothstep(0.004, 0.012, rises);
}
float breaker_room(WaterBed w, float2 xz, float level, float ground, float deepest, float2 shoreward, float shelves) {
    float highest = -1.0e6;
    float last = -1.0e6;
    for (uint k = 0u; k < 5u; ++k) {
        float there;
        float2 unused;
        if (!bed_ground(w, xz - shoreward * k_breaker_room[k], there, unused)) {
            there = -1.0e6;
        }
        highest = max(highest, min(last, there));
        last = there;
    }
    float open = 1.0 - smoothstep(-clamp(5.0 * shelves, 0.02, 0.1), 0.0, highest - ground);
    if (open > 0.0) {
        open *= breaker_turn(w, xz, level, ground, deepest, shoreward, shelves);
    }
    return open;
}
// The swell's share left `r` metres from the camera on a sea whose still level is `level` (camera-relative)
// and whose waves are `scale`, over ground at `ground`: 1 over deep water, rising a little as the swell
// starts to feel the bed, none where the ground stands over the level; the open sea's again by the reach's edge.
float shoaling(float r, float level, float scale, float ground) {
    if (!(scale > 0.0)) {
        return 1.0;
    }
    const float s = saturate((level - ground) / (k_shoal_depth * max(scale, 0.25)));
    const float here = s * s * (3.0 - 2.0 * s) * (1.0 + k_shoal_rise * 4.0 * s * (1.0 - s) * (1.0 - s));
    return lerp(here, 1.0, smoothstep(k_bed_reach * (2.0 / 3.0), k_bed_reach, r));
}

// --- Breakers ---
//
// Where the bed shelves up to a shore the sea's waves run in as lines along the depth's contours (the
// surf's own phase: k_surf_spacing of depth apart, one every k_surf_period), and here they are made of
// the sea's own corners: each wave rises as the bed comes up, its crest pushed on toward the shore so its
// front steepens until it stands upright at the breaking depth (a height alone cannot: the corners move
// sideways, which also gathers them where the face is steep); there a lip is thrown out from the crest and
// curls over onto the water in front (a second drawing of the same corners, `sea_on` 2: those just ahead
// of each crest laid along the lip, the rest left out), and what is left runs on as a bore, falling with
// the depth, to send a thin sheet up the beach and back (the swash). All from the ground's heights
// (`WaterBed`), so only within k_bed_reach of the camera; a wave's push fades out where the sea's triangles
// are too coarse to carry it: a crest is never narrower than 2.2 of them, so far waves are rounder, and no lip
// is thrown where they cannot carry a breaking crest.
static const float k_no_bed_deep = 1000.0;  // a corner's depth, in breaking depths, where no ground is held under it: no pixel
                                            // between it and one that has ground is anywhere near breaking but beside that one
static const float k_breaker_from = 2.0;    // times the breaking depth: where a wave starts to rise
static const float k_breaker_height = 0.7;  // a wave's height where it breaks, of the depth there
static const float k_breaker_wide = 0.22;   // a crest's width as it starts to rise, in waves (a bell's)
static const float k_breaker_width = 0.09;  // and where it breaks
static const float k_breaker_lean = 0.9;    // widths the crest is pushed on at breaking (1.166: its front upright; near that the sea's
                                            // rings, which do not lie along the crest, drew its front as a row of saw teeth: PC water_ocean1)
static const float k_breaker_steep = 0.14;  // a wave's most height, of its length
static const float k_breaker_long = 40.0;   // metres: the longest wave whose crest is pushed on by its whole share (and throws a lip)
static const float k_lip_from = 1.1;        // times the breaking depth at which the lip starts out
static const float k_lip_to = 0.55;         // and at which it has fallen
static const float k_lip_window = 0.25;     // waves ahead of the crest whose corners make the lip
static const float k_lip_throw = 1.6;       // wave heights the lip's edge has gone out ahead of the crest when it lands
static const float k_swash = 0.35;          // the swash's run up the beach, of a breaking wave's height (water.h's k_water_swash: keep in step, with k_breaker_height and k_break_depth)
static const float k_swash_from = 0.25;     // metres of depth over which its film comes in
static const float k_swash_film = 0.04;     // metres of water at the swash's edge

struct Breaking {
    float3 move;     // metres the corner moves (the wave, or the swash's sheet)
    float2 slope;    // the wave's rise a metre along x, z where the corner now is
    float cycles;    // waves, by the depth and the clock: whole at a crest, more behind it
    float deep;      // the depth here, in breaking depths
    float on;        // how much of all this holds here (0: none, the surf as the pixels have it)
    float3 lip;      // where the corner lies on its wave's lip (camera-relative)
    float lip_slope; // the lip's fall a metre toward the shore there
    float2 shoreward;
    float lip_along; // 0 at the crest to 1 at the lip's edge
    float lip_thrown; // 0 as it starts out to 1 as it lands
    float lip_on;    // 0: no lip here
    float kept_out;  // how much of the breakers' foam is left out here (breaker_room)
};

// The surf's size: a sea's waves and surf, and the wind's.
float breaker_size(float waves, float surf) { return saturate(waves) * saturate(surf) * (0.4 + 0.6 * push.surf); }

Breaking breaking(WaterBed w, float2 xz, float level, float waves, float surf, float ground, float2 cell_rise) {
    Breaking o;
    o.move = float3(0.0, 0.0, 0.0);
    o.slope = float2(0.0, 0.0);
    o.cycles = 0.0;
    o.deep = 0.0;
    o.on = 0.0;
    o.lip = float3(0.0, 0.0, 0.0);
    o.lip_slope = 0.0;
    o.shoreward = float2(0.0, 0.0);
    o.lip_along = 0.0;
    o.lip_thrown = 0.0;
    o.lip_on = 0.0;
    o.kept_out = 0.0;
    const float r = length(xz);
    const float size = breaker_size(waves, surf);
    float2 rise = cell_rise;
    // (`on`: 1 with the shoaling on, 2 with the breakers.)
    if (!(size > 0.01) || (w.on & 2u) == 0u) {
        return o;
    }
    // (Where nothing breaks its phase and depth are still the place's own: the pixels between a corner that
    // breaks and one that does not run from the one's to the other's. At 0 they ran through every depth in
    // between, and stairs of white ticks lay on the sea where the breakers begin: PC water_ocean31.)
    o.deep = (level - ground) / (k_break_depth * size);
    o.cycles = (level - ground) / k_surf_spacing + push.surf_clock / k_surf_period - 0.25;
    // (Only where water could break or the sheet run: the wider look at the bed is not taken elsewhere.)
    if (level - ground > 2.5 * k_break_depth * size || ground - level > 1.0) {
        return o;
    }
    float2 shelf;
    if (bed_shelf(w, xz, shelf)) {
        rise = shelf;
    }
    const float m = length(rise);
    const float2 shoreward = rise / max(m, 1e-5);
    o.shoreward = shoreward;
    // (Where the bed shelves, as the surf's foam: not over a level bed, not at an edge.)
    const float held = saturate(m / k_surf_shelving) * saturate(2.0 - m / k_surf_edge) *
                       (1.0 - smoothstep(k_bed_reach * (2.0 / 3.0), k_bed_reach, r));
    if (!(held > 0.0)) {
        return o;
    }
    // (A place that stays with the ground as the camera moves: the bed's tiles count it.)
    const float tile = float(w.samples) * w.spacing;
    const int wrap = max(int(k_weather_wrap / max(tile, 1.0)), 1);
    const float2 at = float2(float(((w.tile_x % wrap) + wrap) % wrap), float(((w.tile_z % wrap) + wrap) % wrap)) * tile + (xz - w.corner);
    const float break_depth = k_break_depth * size;
    const float height = k_breaker_height * break_depth;
    // (Crests waver a little off the contours, and one wave breaks sooner here and later there along it.)
    const float depth = level - ground + (weather_noise(at, 16.0, 91u) - 0.5) * 0.12 * size;
    const float cycles = depth / k_surf_spacing + push.surf_clock / k_surf_period - 0.25;
    float a = cycles - floor(cycles);
    if (a > 0.5) {
        a -= 1.0;
    }
    o.cycles = cycles;
    o.deep = depth / break_depth + (weather_noise(at, 32.0, 92u) - 0.5) * 0.3;
    o.on = held;
    const float room = breaker_room(w, xz, level, ground, 2.5 * break_depth, shoreward, m);
    o.kept_out = held * (1.0 - room); // (of `on`: so it is the same share between a corner that holds and one that does not)
    const float x = o.deep - a * k_surf_spacing / break_depth; // its crest's depth
    // (A wave's length here, by how the bed shelves; over a bed nearly level the waves are long and their
    // crests are pushed on no further than a wave k_breaker_long long would be: they spill, and do not stand up.)
    const float wavelength = k_surf_spacing / max(m, k_surf_shelving);
    const float pushed = min(1.0, k_breaker_long / wavelength);
    const float triangle = 0.03 * r + 0.02;
    if (x > 0.0 && x < k_breaker_from) {
        const float rising = smoothstep(k_breaker_from, 1.0, x);
        // (Its crest stands until its lip has landed, then falls to the bore's: a share of the depth.)
        const float env = x >= 1.0 ? rising : lerp(0.79 * x, 1.0, smoothstep(k_lip_to, 0.85, x));
        const float shaped = x >= 1.0 ? rising : 1.0;
        // A crest never narrower than the sea's triangles can carry (2.2 of them): far off the waves are
        // rounder, and past a third of a wave a triangle they are gone.
        const float coarse = 2.2 * triangle / wavelength;
        const float width = max(lerp(k_breaker_wide, k_breaker_width, shaped), coarse);
        const float full = min(height, k_breaker_steep * wavelength) * held * room * (1.0 - smoothstep(0.2, 0.35, coarse));
        const float crest = full * env;
        const float bell = exp(-(a * a) / (width * width));
        const float bell_rise = -2.0 * a / (width * width) * bell; // a wave of phase
        // (The crest pushed on: at 1.166 widths its front would stand upright.)
        // (By the crest's own width, not the width the triangles widen it to: a crest's place must not move
        // with the camera's distance; far off its front is only less steep. And none where the wave is none:
        // a corner pushed on with no height beside one unmoved folds the sea.)
        const float narrow = lerp(k_breaker_wide, k_breaker_width, shaped);
        const float lean = k_breaker_lean * narrow * shaped * pushed * held * room * (1.0 - smoothstep(0.2, 0.35, coarse));
        const float push_on = lean * wavelength * bell;
        o.move = float3(shoreward.x * push_on, crest * bell, shoreward.y * push_on);
        // (Toward the shore the phase falls: the height's rise a metre, over how the corners were gathered.)
        const float along = clamp(-(crest * bell_rise / wavelength) / max(1.0 - lean * bell_rise, 0.12), -4.0, 4.0);
        o.slope = shoreward * along;
        // The lip: thrown out level from the crest and falling to the water ahead of the face, while the
        // crest's depth falls from k_lip_from to k_lip_to breaking depths; the corners up to k_lip_window
        // ahead of the crest lie along it, those behind at the crest and those further ahead at its edge.
        // (Only where a few rows of triangles lie along it; fading out before.)
        const float fine = 1.0 - smoothstep(0.16, 0.22, coarse);
        // (The crest's place is worked out from each corner's own bed, less surely the further ahead of the
        // crest it is: so the corners just behind the crest stay on the wave itself, where the lip joins it,
        // and only a strip past the window lies along the lip's edge.)
        const float thrown_whole = fine * saturate((crest - 0.08) / 0.08) * saturate((pushed - 0.8) / 0.2);
        if (x < k_lip_from && x > k_lip_to && thrown_whole > 0.0 && a < 0.05 && a > -(k_lip_window + 0.05)) {
            const float thrown = saturate((k_lip_from - x) / (k_lip_from - k_lip_to));
            const float u = saturate(-a / k_lip_window);
            const float out_by = k_lip_throw * full * thrown * u;
            const float down_by = crest * (thrown * u) * (thrown * u);
            const float2 apex = xz + shoreward * ((a + lean) * wavelength);
            o.lip = a >= 0.0 ? float3(xz.x, level, xz.y) + o.move
                             : float3(apex.x + shoreward.x * out_by, max(level + crest - down_by, level + 0.03),
                                      apex.y + shoreward.y * out_by);
            o.lip_slope = a >= 0.0 ? along : -clamp(2.0 * crest * thrown * u / max(k_lip_throw * full, 1e-3), 0.0, 6.0);
            o.lip_along = u;
            o.lip_thrown = thrown;
            o.lip_on = thrown_whole;
            // (Seen from the sea side the wave hides its lip: the water has no depth to tell, so a corner the
            // eye's ray reaches only under the crest is left out.)
            const float past = dot(shoreward, apex);
            if (a < 0.0 && past > 0.0 && o.lip.y * past / (past + out_by) < level + crest) {
                o.lip_on = 0.0;
            }
        }
    }
    // The swash: after each crest comes to the water's edge a thin sheet runs up the beach and back.
    const float since = frac(push.surf_clock / k_surf_period - 0.25 + (weather_noise(at, 16.0, 93u) - 0.5) * 0.2);
    const float run = since < 0.3 ? sin(1.5707963 * since / 0.3) : max(cos(1.5707963 * (since - 0.3) / 0.5), 0.0);
    const float top = k_swash * height * run * held * (0.7 + 0.6 * weather_noise(at, 8.0, 94u));
    const float over = ground - level;
    // (Its film no more than the swash itself is, and coming in over the last of the depth before it: whole at once, the
    // sea's corners there stood a hand higher than those beside them, a saw's teeth all along a calm or frozen
    // shore, PC water_cold1.)
    const float film = saturate(top / 0.06);
    if (over > -k_swash_from && over < top) {
        o.move.y = max(o.move.y, max(over, 0.0) + film * saturate(1.0 + over / k_swash_from) *
                                     (k_swash_film + 0.05 * saturate(1.0 - max(over, 0.0) / max(top, 1e-3))));
    } else if (over >= top && over < top + 0.3 && top > 0.0) {
        // (Past its edge the sheet goes into the ground along the ground: its edge lies on the beach's
        // contour, not along the sea's triangles.)
        o.move.y = max(o.move.y, top + film * (k_swash_film + 0.4 * (over - top)));
    }
    return o;
}

struct WaterVaryings {
    float4 position : SV_Position;
    float3 world : WORLD;   // camera-relative
    float2 flow : FLOW;     // m/s
    float rapids : RAPIDS;  // 0 to 1
    float2 slope : SLOPE;   // the surface's rise a metre along x, z
    float3 fall : FALL;     // a fall's sheet: metres across from its left edge, seconds fallen, its width (else all 0)
    float3 course : COURSE; // a river's own place: metres across from its left bank, metres down it (wrapped), 1 (else all 0)
    nointerpolation uint look : LOOK;
    float shown : SHOWN;    // how much of it is left over the sea it spreads on (a river's plume; else 1)
    float shoal : SHOAL;    // the swell's share left here (1 over deep water; none on dry ground)
    float4 breaker : BREAKER; // a sea's breakers: the wave's rise a metre along x, z; waves by depth and clock; depth in breaking depths
    float4 lip : LIP;       // how much of the breakers holds; a lip's drawing: along it (0 crest to 1 edge), thrown (0 to 1), 1 where left out (the sea itself: x, and in y its foam kept out)
    float3 chop : CHOP;     // a sea's place before the chop moved it (camera-relative x, z), and the chop's share there (0: none)
    float fast : FAST;      // how much more a sea freezes here for the shore it lies fast to (0 to 0.5)
    float kept : SV_ClipDistance0; // under 0 at a corner left out of the lips' drawing: its triangles are cut away there
};

[shader("vertex")]
WaterVaryings vs_main(uint vertex_id : SV_VertexID) {
    ByteAddressBuffer b = read_buffer(push.data);
    float3 p;
    uint look;
    float2 flow = float2(0.0, 0.0);
    float shown = 1.0;
    float rapids = 0.0;
    uint slope = 0u;
    if (push.sea_on != 0u) {
        // A sea's rings round the camera, near to far (a wave hides what is behind it before that is shaded), its lips'
        // far to near (blended over one another): each band's two triangles a segment, then the fan at the camera.
        const uint t = vertex_id / 3u;
        const uint corner = vertex_id % 3u;
        const uint band_triangles = (push.sea_rings - 2u) * 2u * k_sea_segments;
        uint ring;
        uint segment;
        if (t < band_triangles) {
            const uint nth = t / (2u * k_sea_segments);
            const uint band = push.sea_on == 1u ? nth + 1u : push.sea_rings - 2u - nth;
            const uint local = t % (2u * k_sea_segments);
            const uint s = local / 2u;
            // (band, s), (band + 1, s), (band + 1, s + 1); (band, s), (band + 1, s + 1), (band, s + 1)
            const bool second = (local & 1u) != 0u;
            ring = corner == 0u ? band : (second && corner == 2u ? band : band + 1u);
            segment = corner == 0u ? s : (second ? s + 1u : s + (corner == 2u ? 1u : 0u));
        } else {
            const uint s = t - band_triangles;
            ring = corner == 0u ? 0u : 1u;
            segment = corner == 0u ? 0u : s + (corner == 2u ? 1u : 0u);
        }
        const float r = asfloat(b.Load(push.sea_radii_offset + ring * 4u));
        const float angle = 6.2831853 * float(segment % k_sea_segments) / float(k_sea_segments);
        p = float3(r * cos(angle), push.sea_level, r * sin(angle));
        look = push.sea_look | k_swell_bit;
    } else {
        const uint index = b.Load(push.indices_offset + vertex_id * 4u);
        const uint at = push.vertices_offset + index * 32u;
        p = asfloat(b.Load3(at));
        look = b.Load(at + 12u);
        const uint2 flow_bits = b.Load2(at + 16u);
        flow = asfloat(uint2(flow_bits.x & ~0xffu, flow_bits.y));
        shown = 1.0 - float(flow_bits.x & 0xffu) / 255.0;
        rapids = asfloat(b.Load(at + 24u));
        slope = b.Load(at + 28u);
    }
    if (push.sea_on == 0u && (look & k_fall_bit) == 0u) {
        // The tide: a river's plume goes with the sea it lies on, its mouth as world::tidal_level has it. Down no
        // farther than a thin sheet over its bed: at low water it runs on over the flats, out to the sea.
        const float2 tide = asfloat(b.Load2(push.looks_offset + min(look & k_look_mask, push.look_count - 1u) * k_look_bytes + 56u));
        if (tide.y != 0.0) {
            const bool plume = (look & k_swell_bit) != 0u;
            const float over = saturate((p.y - tide.x) / max(-4.0 * tide.y, 0.5));
            float moved = plume ? p.y + tide.y : tide.y > 0.0 ? max(p.y, tide.x + tide.y) : p.y + tide.y * (1.0 - over * over * (3.0 - 2.0 * over));
            if (tide.y < 0.0) {
                const float moved_free = moved;
                const float r = length(p.xz);
                const WaterBed bed = load_bed();
                float ground = 0.0;
                float2 rise = float2(0.0, 0.0);
                const bool held = r < k_bed_reach && bed.on != 0u && bed.samples != 0u && bed_ground(bed, p.xz, ground, rise);
                if (held) {
                    moved = max(moved, min(p.y, ground + (plume ? 0.06 : 0.15)));
                }
                if (!plume) {
                    // (Where no ground is held it may be lower than its bed: down by what any river has, no more.)
                    const float far = max(moved_free, p.y - 0.6);
                    moved = held ? lerp(moved, far, smoothstep(0.8 * k_bed_reach, k_bed_reach, r)) : far;
                }
            }
            p.y = moved;
        }
    }
    float shoal = 1.0;
    float4 breaker = float4(0.0, 0.0, 0.0, k_no_bed_deep);
    float4 lip = float4(0.0, 0.0, 0.0, 0.0);
    float3 chop = float3(0.0, 0.0, 0.0);
    bool gone = false;
    float fast = 0.0;
    if ((look & k_swell_bit) != 0u) {
        // Risen or fallen with the swell, by its look's waves.
        const uint look_at = push.looks_offset + min(look & k_look_mask, push.look_count - 1u) * k_look_bytes;
        const float waves = asfloat(b.Load(look_at + 28u));
        // (A sea's corner within the bed's reach: the ground under it looked up once, for both.)
        const float still = p.y;
        const float r = length(p.xz);
        bool bedded = false;
        const WaterBed bed = load_bed();
        float ground = 0.0;
        float2 rise = float2(0.0, 0.0);
        // (A plume's too: the swell dies away under it over the shallows as the sea's does.)
        if (r < k_bed_reach) {
            bedded = bed.on != 0u && bed.samples != 0u && bed_ground(bed, p.xz, ground, rise);
        }
        if (bedded) {
            // (By the ground under the place, not what the view meets behind it: the floes stay as they are
            // whoever looks, and whatever stands in the water.)
            fast = 0.5 * exp(-max(still - ground, 0.0) / k_floe_shore) * saturate((k_bed_reach - r) / 48.0);
        }
        if (bedded && (bed.on & 1u) != 0u) {
            shoal = shoaling(r, still, waves, ground);
        }
        const float rode = swell_at(p.xz, waves).height * shoal;
        p.y += rode;
        chop = float3(p.xz, 0.0);
        const WaterChop wind_sea = load_chop();
        float3 chopped = float3(0.0, 0.0, 0.0);
        if ((wind_sea.on & 1u) != 0u) {
            // The wind's shorter waves over the swell, dying away over the shallows with it (what rides the
            // swell without being the sea's own mesh, a river's plume: as its 2 m triangles can follow).
            chop.z = shoal * saturate(waves);
            chopped = chop_move(wind_sea, p.xz, push.sea_on != 0u ? max(k_swell_mesh * r, 0.025) : 2.0) * chop.z;
            p += chopped;
        }
        if (push.sea_on == 2u) {
            gone = true; // (but on a wave's lip, below)
        }
        const uint giants = giant_count();
        const float triangle = k_swell_mesh * r + 0.02;
        const float2 lies = chop.xy;
        float3 carried = float3(0.0, 0.0, 0.0); // (what the breakers' lips are moved by with it)
        for (uint n = 0u; n < giants; ++n) {
            const GiantHere big = giant_at(n, lies, triangle);
            if (big.on) {
                carried += float3(big.dir.x * big.move.x, big.move.y, big.dir.y * big.move.x);
                if (push.sea_on != 2u) {
                    p += float3(big.dir.x * big.move.x, big.move.y + giant_lumps(big, big.ahead, big.across, triangle), big.dir.y * big.move.x);
                }
            }
            // Its lip, as the breakers' (`breaking`): thrown out from the crest, falling to the water ahead of its face,
            // by the corners just ahead of the crest. (Where a few of the sea's triangles lie along it.)
            const float window = k_giant_window * big.whole;
            const float fine = 1.0 - smoothstep(0.2, 0.28, triangle / window);
            if (push.sea_on == 2u && big.on && gone && big.thrown > 0.0 && big.thrown < 1.0 && fine > 0.0 && big.side > 0.05 && big.ahead > -0.2 * window && big.ahead < 1.2 * window) {
                const float u = saturate(big.ahead / window);
                const float out_by = k_giant_throw * big.tall * big.thrown * u;
                const float down_by = big.tall * (big.thrown * u) * (big.thrown * u);
                const float2 apex = lies + big.dir * (big.lean - big.ahead);
                const bool behind = big.ahead <= 0.0;
                const float3 lip_at = behind ? float3(lies.x + big.dir.x * big.move.x, still + big.move.y, lies.y + big.dir.y * big.move.x)
                                             : float3(apex.x + big.dir.x * out_by, max(still + big.tall - down_by, still - k_giant_trough * big.tall), apex.y + big.dir.y * out_by);
                // (Seen from the sea side the wave hides it, as the breakers'.)
                const float past = dot(big.dir, apex);
                if (behind || !(past > 0.0 && lip_at.y * past / (past + out_by) < still + big.tall)) {
                    gone = false;
                    p = lip_at + chopped;
                    p.y += rode;
                    breaker.xy = big.dir * (behind ? big.along : -clamp(2.0 * big.tall * big.thrown * u / max(k_giant_throw * big.tall, 1e-3), 0.0, 6.0));
                    lip = float4(fine, u, big.thrown, 0.0);
                }
            }
        }
        const bool giant_lip = push.sea_on == 2u && !gone;
        if (bedded && push.sea_on != 0u && !giant_lip) {
            // (The breakers at the corner's own place: where the chop moved it is not where its wave is.)
            const Breaking k = breaking(bed, chop.xy, still, waves, asfloat(b.Load(look_at + 32u)), ground, rise);
            breaker = float4(k.slope, k.cycles, k.deep);
            lip = float4(k.on, k.kept_out, 0.0, 0.0);
            if (push.sea_on == 2u) {
                // The lips' drawing: a corner on its wave's lip, or left out.
                // (Past k_lip_far the mesh's triangles are metres long: a lip there was a row of white ticks
                // standing off the shore, PC water_ocean9.)
                gone = k.lip_on == 0.0 || r > k_lip_far;
                p = k.lip + chopped + carried;
                p.y += rode; // (the lip rides the swell and the chop its wave does)
                breaker.xy = k.shoreward * k.lip_slope;
                lip = float4(k.on * k.lip_on, k.lip_along, k.lip_thrown, gone ? 1.0 : 0.0);
            } else {
                p += k.move;
            }
        }
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    WaterVaryings o;
    // (A corner left out of the lips' drawing: off the screen, its triangles with it or their pixels dropped.)
    o.position = gone ? float4(2.0, 2.0, 0.5, 1.0) : to_clip(f, p);
    if (by_depth()) {
        o.position.z *= k_by_depth;
    }
    if (push.sea_on == 2u && !gone) {
        // (A lip's root lies on the crest it leaves, the same place summed in another order: tested against
        // the sea's depth it would win or lose pixel by pixel. A thousandth nearer, reverse-Z: it wins, as
        // it did when it was only drawn later.)
        o.position.z *= 1.001;
    }
    o.world = p;
    o.flow = flow;
    o.fall = float3(0.0, 0.0, 0.0);
    if ((look & k_fall_bit) != 0u) {
        // (Its width where the rapids are kept: a fall's sheet is all white water.)
        o.fall = float3(float((look >> 9u) & 0xfu) / 15.0 * rapids, float((look >> 13u) & 0x1ffffu) / 256.0, rapids);
        rapids = 1.0;
    }
    o.course = float3(0.0, 0.0, 0.0);
    if ((look & k_fall_bit) == 0u && ((look >> 22u) & 0xffu) != 0u) {
        // (k_water_course_rapids: the rapids' steps, the river's width, and what is left of the quarter metre across.)
        const float left = (frac(rapids) - 0.5) / 0.98;
        const uint whole = uint(rapids);
        rapids = float(whole & 0xffu) / 255.0;
        o.course = float3((float(((look >> 22u) & 0xffu) - 1u) + left) / 4.0, float((look >> 9u) & 0x1fffu) * (k_course_period / 8191.0), 1.0 + float(whole >> 8u) / 4.0);
    }
    o.rapids = rapids;
    // (What rides the swell lies as the sea: how far it has thinned out over it in the slope's place; other water's
    // in the last bits of its flow.)
    const bool rides = (look & k_swell_bit) != 0u;
    o.slope = rides ? float2(0.0, 0.0) : float2(float(int(slope << 16) >> 16), float(int(slope) >> 16)) * (k_slope_most / 32767.0);
    o.shown = rides ? 1.0 - float(slope & 0xffffu) / 65535.0 : shown;
    o.look = look;
    o.shoal = shoal;
    o.breaker = breaker;
    o.lip = lip;
    o.chop = chop;
    o.fast = fast;
    // (A triangle with a corner left out is cut back to nearly nothing at its kept corners: stretched to
    // that corner off the screen it lay over the sea as a sheet, PC water_ocean1.)
    o.kept = gone ? -1.0 : 1.0e-4;
    return o;
}

struct Look {
    float3 color;
    float turbidity;
    float3 absorption;
    float waves;
    float surf; // the share of the surf running in to its shores (a narrow lake's none)
    float caps; // of the wind's whitecaps (a river's none)
    float litter;  // how many leaves and twigs float on it (0 to 1)
    float carried; // metres downstream they have gone by now, wrapped at k_course_period (under 0: it does not run)
    float lilies;   // how much of its shallows lily pads cover (0 to 1; still water)
    float plankton; // how strongly it glows by night where it is stirred (0 to 1)
    float level;    // where its surface lies still (camera-relative: a lake's), for its lily pads; a river's with a tide in it: the sea's
    // (And at 60 how far the tide moves it: vs_main's.)
};

Look load_look(uint index) {
    ByteAddressBuffer b = read_buffer(push.data);
    const uint at = push.looks_offset + min(index, push.look_count - 1u) * k_look_bytes;
    const float4 a = asfloat(b.Load4(at));
    const float4 c = asfloat(b.Load4(at + 16u));
    Look l;
    l.color = a.xyz;
    l.turbidity = a.w;
    l.absorption = c.xyz;
    l.waves = c.w;
    const float4 e = asfloat(b.Load4(at + 32u));
    l.surf = e.x;
    l.caps = e.y;
    l.litter = e.z;
    l.carried = e.w;
    const float3 g = asfloat(b.Load3(at + 48u));
    l.lilies = g.x;
    l.plankton = g.y;
    l.level = g.z;
    return l;
}

// The surface's normal at camera-relative `xz`: the waves' slopes summed,
// each faded out as it gets shorter than a few pixels `footprint` wide.
// `crest`: 0 in the troughs to 1 on the crests (0.5 where the waves fade).
float3 wave_normal(float2 xz, float footprint, float scale, out float crest) {
    ByteAddressBuffer b = read_buffer(push.data);
    float2 slope = float2(0.0, 0.0);
    float height = 0.0;
    float total = 0.0;
    [loop]
    for (uint i = 0; i < push.wave_count; ++i) {
        const uint at = push.waves_offset + i * 32u;
        const float4 w = asfloat(b.Load4(at));
        const float phase = asfloat(b.Load(at + 16u));
        const float2 dir = w.xy;
        const float k = w.z;
        const float wavelength = 6.2831853 / k;
        const float seen = saturate(wavelength / max(footprint * 4.0, 1e-6) - 1.0);
        total += 1.0;
        if (seen <= 0.0) {
            continue; // (too short for the pixel: nothing of it)
        }
        const float theta = k * dot(dir, xz) + phase;
        slope += dir * (w.w * scale * seen * cos(theta));
        height += seen * sin(theta);
    }
    crest = saturate(0.5 + 0.5 * height / max(total * 0.5, 1.0));
    return normalize(float3(-slope.x, 1.0, -slope.y));
}

// The camera-relative ray through a pixel's centre, a metre deep along the view.
float3 pixel_ray(Frame f, float2 position) {
    const float2 ndc = position / float2(f.width, f.height) * float2(2.0, -2.0) + float2(-1.0, 1.0);
    return f.ray_x.xyz * ndc.x + f.ray_y.xyz * ndc.y + f.ray_z.xyz;
}

float3 water_extinction(Look look) {
    return max(look.absorption + look.turbidity * k_scatter_per_turbidity, float3(1e-3, 1e-3, 1e-3));
}

// What the water scatters at its surface: its colour lit by the sky and
// the sun (`sun`: how much of the sun reaches).
float3 water_source(Frame f, Look look, float sun) {
    const float3 sky_up = ambient_light(f, float3(0.0, 1.0, 0.0));
    return look.color * (sky_up + f.sun_light.rgb * (saturate(f.sun_direction.y) * sun * 0.31830989));
}

// The water's own light along a view `length` metres through it, from
// `start_depth` metres under the surface heading `vy` up (the view's
// direction's y): single scattering of `source`, the light dimmed by the
// water above each point (extinction `sigma`) and by the water back to
// the start. (The view stays under the surface: start_depth - vy * length >= 0.)
float3 water_glow(float3 source, float3 sigma, float start_depth, float length, float vy) {
    const float a = max(1.0 - vy, 1e-3);
    return source * exp(-sigma * max(start_depth, 0.0)) * (1.0 - exp(-sigma * (max(length, 0.0) * a))) / a;
}

// How much the waves gather the sun's light (1: as still water lets it
// through, up to 5) on a bed `depth` metres under the surface at
// camera-relative `xz`, a pixel there `footprint` metres wide; `l`: toward
// the sun. (See the top.)
float caustic(float2 xz, float depth, float footprint, float scale, float3 l) {
    if (depth <= 0.0 || scale <= 0.0 || l.y <= 0.0) {
        return 1.0;
    }
    // The sun's ray, bent by the still surface, came through it here.
    const float3 t = refract(-l, float3(0.0, 1.0, 0.0), 1.0 / 1.33);
    float2 at = xz + t.xz * (depth / min(t.y, -1e-3));
    // (Pushed about a little, by more than the shortest waves' length: a few sines alone gather the light
    // into a lattice as regular as a net's, which the sea's bed never shows.)
    at += (float2(weather_noise(at, 5.0, 83u), weather_noise(at, 5.0, 89u)) - 0.5) * 3.0 +
          (float2(weather_noise(at, 1.7, 97u), weather_noise(at, 1.7, 101u)) - 0.5) * 0.8;
    ByteAddressBuffer b = read_buffer(push.data);
    // The waves' curvature there (each wave's slope changing across it).
    float3 m = float3(0.0, 0.0, 0.0); // xx, xz, zz
    [loop]
    for (uint i = 0; i < push.wave_count; ++i) {
        const uint w_at = push.waves_offset + i * 32u;
        const float4 w = asfloat(b.Load4(w_at));
        const float phase = asfloat(b.Load(w_at + 16u));
        const float wavelength = 6.2831853 / w.z;
        const float seen = saturate(wavelength / max(footprint * 4.0, 1e-6) - 1.0);
        const float bend = w.w * scale * seen * w.z * sin(w.z * dot(w.xy, at) + phase);
        m += float3(w.x * w.x, w.x * w.y, w.y * w.y) * bend;
    }
    // A ray through a surface leaning by slope s turns about (1 - 1 / 1.33) s.
    const float c = depth * (1.0 - 1.0 / 1.33) * k_caustic_ripples;
    // (m is minus the height's curvature: a crest, a lens, gathers.)
    const float det = (1.0 - c * m.x) * (1.0 - c * m.z) - c * c * m.y * m.y;
    const float gathered = min(1.0 / max(abs(det), 0.2), 5.0);
    return lerp(1.0, gathered, exp(-depth / k_caustic_fade));
}

// How much of what a lit bed shows the caustics gather: the sun's share of
// the light from above (`sun`: how much of it reaches), the sky's the rest.
float caustic_weight(Frame f, float sun) {
    const float3 luma = float3(0.2126, 0.7152, 0.0722);
    const float from_sun = dot(f.sun_light.rgb, luma) * saturate(f.sun_direction.y) * sun * 0.31830989;
    const float from_sky = dot(ambient_light(f, float3(0.0, 1.0, 0.0)), luma);
    return from_sun / max(from_sun + from_sky, 1e-6);
}

// (Rain's rings on the water: rain_rings, sky_common.slang, which puddles share.)

// How far the waves' crests spread round 0.5 (crest is 0.5 plus the mean
// of the sines drawn, each faded as the pixel `footprint` outgrows it): the
// standard deviation, a quarter with every wave drawn, 0 with none.
float crest_spread(float footprint) {
    ByteAddressBuffer b = read_buffer(push.data);
    float sum = 0.0;
    [loop]
    for (uint i = 0; i < push.wave_count; ++i) {
        const float k = asfloat(b.Load(push.waves_offset + i * 32u + 8u));
        const float seen = saturate((6.2831853 / k) / max(footprint * 4.0, 1e-6) - 1.0);
        sum += seen * seen;
    }
    return sqrt(sum * 0.5) / max(float(push.wave_count), 1.0);
}

// The upper tail of the standard normal past x (Abramowitz and Stegun 7.1.26's erfc).
float normal_tail(float x) {
    const float z = abs(x) * 0.70710678;
    const float t = 1.0 / (1.0 + 0.3275911 * z);
    const float erfc = t * (0.254829592 + t * (-0.284496736 + t * (1.421413741 + t * (-1.453152027 + t * 1.061405429)))) *
                       exp(-z * z);
    return x >= 0.0 ? 0.5 * erfc : 1.0 - 0.5 * erfc;
}

// Whitecaps (W5c): open water foams on its highest crests in a strong
// wind, `share` of it (push.whitecaps): the crests above 0.5 plus the
// spread times `z` (push.whitecap_z: the top `share` of a normal spread).
// Crests are clamped at 1, so past 0.97 the line stays there and the foam
// thins to match (a light wind's few caps). Where the waves are too fine
// to draw, the foam is the share itself, spread evenly (far water lighter
// in a gale). Broken up (its mean kept but where it is solid) by a noise drifting with the
// wind over the ground place `at` (with the sky's: `placed`), cross-faded
// over the weather's clock, each octave smoothed to its mean as the pixel
// outgrows it.
float whitecap_foam(float share, float z, float crest, float waves, float footprint, float2 at, bool placed,
                    float2 wind, float clock) {
    if (share <= 0.0 || waves <= 0.0) {
        return 0.0;
    }
    const float spread = crest_spread(footprint);
    float line = 0.5 + spread * z;
    float strength = 1.0;
    if (line > 0.97) {
        line = 0.97;
        strength = saturate(share / max(normal_tail(0.47 / max(spread, 1e-4)), 1e-6));
    }
    // (The crests' line only once nearly every wave is drawn: with a few,
    // no crest reaches it, and the share is the better guess.)
    const float resolved = smoothstep(0.2, 0.25, spread);
    const float on_crest = saturate((crest - line) / 0.02) * strength;
    float foam = lerp(share, on_crest, resolved);
    if (placed && foam > 0.0) {
        const float f = clock / k_rain_cycle;
        const float2 drift = wind * 0.6; // metres a second the breakup drifts
        const float2 at0 = at - drift * clock;
        const float2 at1 = at - drift * (clock - k_rain_cycle);
        const float coarse_seen = saturate(2.0 - footprint / 1.6);
        const float fine_seen = saturate(2.0 - footprint / 0.4);
        const float n0 = lerp(0.5, weather_noise(at0, 3.2, 41u), coarse_seen) * 0.6 + lerp(0.5, weather_noise(at0, 0.8, 43u), fine_seen) * 0.4;
        const float n1 = lerp(0.5, weather_noise(at1, 3.2, 41u), coarse_seen) * 0.6 + lerp(0.5, weather_noise(at1, 0.8, 43u), fine_seen) * 0.4;
        foam *= 0.2 + 1.6 * lerp(n0, n1, f); // (mean 1: thin foam keeps its share, solid foam loses about a tenth)
    }
    return saturate(foam) * saturate(waves);
}

// What stands in the water (render::WaterObstacle; water plan W4e): right
// after the waves, a count then each (gpu::WaterObstacle). The current
// parted round each as world::obstacle_flow_at_phase has it, to the letter
// (src/world water.cpp: potential flow round a cylinder, Bernoulli's bow
// wave and side dips, the wake, a Karman street of Lamb-Oseen eddies each
// dipping the surface), plus foam: piled at its nose, ringing it where it
// meets the water, trailing off behind it from its sides, gathered in its
// eddies' cores (and a boil over a boulder just covered in fast water).
static const float k_obstacle_strouhal = 0.2;
static const float k_obstacle_carry = 0.8;
static const float k_obstacle_eddies = 4.0;
static const float k_obstacle_least_speed = 0.15;
static const float k_obstacle_reach = 6.0;
static const float k_obstacle_covered = 1.0;
static const float k_obstacle_gravity = 9.81;
static const float k_obstacle_rise = 1.0;
static const float k_obstacle_rise_per = 0.35;
static const float k_obstacle_rise_fade = 0.5;

struct ObstacleField {
    float2 flow;  // added to the water's own (m/s)
    float height; // the surface raised (metres)
    float foam;   // 0 to 1 (before it is broken up)
};

uint obstacles_at() {
    return push.waves_offset + 2u * push.wave_count * 32u; // (after the wind's waves and the shafts')
}

// One obstacle's field at `xz` (camera-relative): `o0` x, z, radius, flow_x;
// `o1` flow_z, covered, phase, level. `foamed`: work out the foam too.
ObstacleField obstacle_one(float4 o0, float4 o1, float2 xz, bool foamed) {
    ObstacleField out;
    out.flow = float2(0.0, 0.0);
    out.height = 0.0;
    out.foam = 0.0;
    const float r = o0.z;
    const float2 current = float2(o0.w, o1.x);
    const float u0 = length(current);
    const bool stands = !(o1.y > 0.0);
    const float side = k_obstacle_reach * r;
    const float2 d = xz - o0.xy;
    if (u0 <= 1e-6) {
        // Still water: no parting, and no froth of its own. (A ring of it round the circle each thing is taken as
        // was a pale sliver against a crate's flat side, PC water_place15; the shore's foam is a rock's.)
        return out;
    }
    const float2 e = current / u0;
    const float2 n = float2(-e.y, e.x);
    const float px = dot(d, e);
    const float py = dot(d, n);
    const bool sheds = stands && u0 >= k_obstacle_least_speed;
    const float spacing = k_obstacle_carry * 2.0 * r / k_obstacle_strouhal;
    const float back = sheds ? r + spacing * k_obstacle_eddies + 3.0 * r : side;
    if (px < -side || px > back || abs(py) > side) {
        return out;
    }
    const float r2 = px * px + py * py;
    if (stands && r2 < r * r) {
        // (In it: hidden by it. Physics pushes what drifts in back out; drawn, stopped.)
        out.flow = -current;
        return out;
    }
    const float part = stands ? 1.0 : 0.5 * saturate(1.0 - o1.y / (k_obstacle_covered * r));
    float u = 0.0;
    float v = 0.0;
    float h = 0.0;
    const float dist = sqrt(r2);
    {
        const float rr2 = max(r2, r * r);
        const float k = r * r / (rr2 * rr2);
        const float far = saturate((side - dist) / (2.0 * r));
        const float pu = -u0 * k * (px * px - py * py) * part * far;
        const float pv = -u0 * k * 2.0 * px * py * part * far;
        u += pu;
        v += pv;
        float ph = (u0 * u0 - ((u0 + pu) * (u0 + pu) + pv * pv)) / (2.0 * k_obstacle_gravity);
        if (px > 0.0 && stands) {
            ph = min(ph, 0.0);
        }
        h += ph;
    }
    float foam = 0.0;
    const float fast = saturate((u0 - 0.3) / 1.2);
    if (stands && foamed) {
        const float gap = max(dist - r, 0.0);
        // Ringing it where it meets the water, piled at its nose.
        foam = max(foam, 0.6 * exp(-gap / (0.06 + 0.04 * u0)) * saturate(0.3 + u0));
        foam = max(foam, saturate(-px / r + 0.3) * exp(-gap / (0.3 * r + 0.1 * u0)) * fast);
    }
    if (sheds) {
        const float travel = max(px - r, 0.0);
        const float sigma = 0.6 * r + 0.08 * travel;
        const float depth = 0.45 * (0.6 * r / sigma) * exp(-travel / (3.0 * spacing)) * saturate((back - px) / (2.0 * r)) *
                            smoothstep(-0.5 * r, 0.5 * r, px);
        u -= u0 * depth * exp(-py * py / (2.0 * sigma * sigma));
        if (foamed && px > 0.0) {
            // Trailing off behind from its sides, spreading and thinning.
            const float edge = r * (1.0 + 0.1 * travel / r);
            const float spread = 0.15 * r + 0.05 * travel;
            const float off = abs(py) - edge;
            foam = max(foam, exp(-off * off / (2.0 * spread * spread)) * exp(-travel / (2.5 * spacing)) * fast);
        }
        const float fade_across = saturate((side - abs(py)) / (1.5 * r));
        const float strength = 2.0 * u0 * 2.0 * r;
        [loop] for (int s = 0; s < 2; ++s) { // (loops: written out, twelve eddies were a good part of this shader)
            const float sign = s == 0 ? 1.0 : -1.0;
            const float ph = frac(s == 0 ? o1.z : o1.z + 0.5);
            const float k0 = floor((px - r) / spacing - ph);
            [loop] for (int j = 0; j < 2; ++j) {
                const float kk = k0 + float(j);
                if (kk < 0.0 || kk >= k_obstacle_eddies) {
                    continue;
                }
                const float age = kk + ph;
                const float gone = 1.0 - age / k_obstacle_eddies;
                const float weight = smoothstep(0.0, 0.3, age) * gone * gone;
                if (weight <= 0.0) {
                    continue;
                }
                const float vx = r + spacing * age;
                const float moved = vx - r;
                const float vy = sign * r * (1.0 + 0.12 * moved / spacing);
                const float core = 0.35 * r * sqrt(1.0 + moved / r);
                const float along = 1.0 - smoothstep(0.5 * spacing, spacing, abs(px - vx));
                const float gamma = -sign * strength * weight * fade_across * along;
                const float ex = px - vx;
                const float ey = py - vy;
                const float d2 = ex * ex + ey * ey;
                const float c2 = core * core;
                const float q = d2 > 1e-12 * c2 ? gamma / (2.0 * 3.14159265) * (1.0 - exp(-d2 / c2)) / d2
                                                : gamma / (2.0 * 3.14159265 * c2);
                u += -q * ey;
                v += q * ex;
                const float spin = gamma / (2.0 * 3.14159265 * core);
                const float there = exp(-d2 / c2);
                h -= 0.69 * spin * spin / k_obstacle_gravity * there;
                if (foamed) {
                    // Froth gathers in an eddy's core as it turns.
                    foam = max(foam, 0.8 * weight * exp(-d2 / (2.25 * c2)) * fast);
                }
            }
        }
    }
    if (!stands && foamed) {
        // A boil over a boulder just covered in fast water.
        const float near_top = saturate(1.0 - o1.y / (0.3 * r));
        const float bx = px - 0.5 * r;
        foam = max(foam, exp(-(bx * bx + py * py) / (r * r)) * saturate((u0 - 1.0) / 2.0) * near_top);
    }
    const float change = length(float2(u, v));
    const float most = 3.0 * u0;
    if (change > most) {
        u *= most / change;
        v *= most / change;
    }
    const float tall = min(r, 1.5);
    out.flow = e * u + n * v;
    // (Rounded off toward it: cut off flat, the dip was a level disc with a rim.)
    out.height = h / sqrt(1.0 + (h / tall) * (h / tall));
    out.foam = saturate(foam);
    return out;
}

// All of them at `xz` (camera-relative): the flow added, the surface's
// slope (rise a metre along x and z: its height worked out a step `step`
// along each), and the foam.
struct ObstaclesHere {
    float2 flow;
    float2 slope;
    float foam;
    bool any;
};
ObstaclesHere obstacles_here(float3 p, float step) {
    const float2 xz = p.xz;
    ObstaclesHere out;
    out.flow = float2(0.0, 0.0);
    out.slope = float2(0.0, 0.0);
    out.foam = 0.0;
    out.any = false;
    ByteAddressBuffer b = read_buffer(push.data);
    const uint at = obstacles_at();
    const uint count = min(b.Load(at), 32u);
    // (Outside the circle round all any of them reaches (gpu::k_water_obstacle_reach radii each): none read.
    // Each one's box alone, 32 of them a pixel, was 0.3 ms of a screen of open sea, PC water_cost2.)
    const float3 around = asfloat(b.Load3(at + 4u));
    const float2 from_all = xz - around.xy;
    if (count == 0u || dot(from_all, from_all) > around.z * around.z || around.z < 0.0) {
        return out;
    }
    [loop] for (uint i = 0; i < count; ++i) {
        const uint o = at + 16u + i * 32u;
        const float4 o0 = asfloat(b.Load4(o));
        const float4 o1 = asfloat(b.Load4(o + 16u));
        // (Out of the box round it where it does anything, or other water (world::obstacle_water):
        // nothing, quickly.)
        const float r = o0.z;
        const float2 d = xz - o0.xy;
        const float side = k_obstacle_reach * r;
        const float u0 = length(float2(o0.w, o1.x));
        if (u0 > 1e-6) {
            const float2 e = float2(o0.w, o1.x) / u0;
            const float px = dot(d, e);
            const float py = dot(d, float2(-e.y, e.x));
            const float back = !(o1.y > 0.0) && u0 >= k_obstacle_least_speed
                                   ? r + k_obstacle_carry * 2.0 * r / k_obstacle_strouhal * k_obstacle_eddies + 3.0 * r
                                   : side;
            if (px < -side || px > back || abs(py) > side) {
                continue;
            }
        } else if (dot(d, d) > side * side) {
            continue;
        }
        const float share = saturate(1.0 - (abs(p.y - o1.w) - (k_obstacle_rise + k_obstacle_rise_per * length(d))) /
                                             k_obstacle_rise_fade);
        if (share <= 0.0) {
            continue;
        }
        const ObstacleField here = obstacle_one(o0, o1, xz, true);
        // (Next to nothing here: its slope not worked out.)
        if (here.foam < 0.01 && dot(here.flow, here.flow) < 1e-6 * max(u0 * u0, 1e-2) && abs(here.height) < 1e-3) {
            continue;
        }
        const float s = max(step, 0.002 * r);
        const ObstacleField along_x = obstacle_one(o0, o1, xz + float2(s, 0.0), false);
        const ObstacleField along_z = obstacle_one(o0, o1, xz + float2(0.0, s), false);
        out.flow += here.flow * share;
        out.slope += float2(along_x.height - here.height, along_z.height - here.height) / s * share;
        out.foam = max(out.foam, here.foam * share);
        out.any = true;
    }
    return out;
}

// Where white water lies: the crests (0 to 1) mixed with value noise over
// the ground place `at` (only with the sky's: `placed`; else the crests
// alone), carried downstream with `flow` from two starts half a period
// apart as the waves are (flowing_normal), each octave smoothed to its mean
// as the pixel outgrows it. Its spread stays the crests' (about 0.5 round
// 0.5), so the white's share is kept.
float white_lumps(float crest, float2 at, float2 flow, float footprint, bool placed) {
    if (!placed) {
        return crest;
    }
    const float t0 = saturate(push.flow_clock / k_flow_period);
    const float t1 = frac(t0 + 0.5);
    const float w = abs(2.0 * t0 - 1.0);
    const float2 at0 = at - flow * ((t0 - 0.5) * k_flow_period);
    // (Slower than 0.1 m/s the two phases come together, as the waves' do.)
    const float running = saturate(length(flow) / 0.1);
    const float2 at1 = at - flow * ((t1 - 0.5) * k_flow_period) + float2(3.7, -2.3) * running;
    const float coarse_seen = saturate(2.0 - footprint / 1.6);
    const float fine_seen = saturate(2.0 - footprint / 0.4);
    const float n0 = lerp(0.5, weather_noise(at0, 1.6, 61u), coarse_seen) * 0.6 + lerp(0.5, weather_noise(at0, 0.8, 63u), fine_seen) * 0.4;
    const float n1 = lerp(0.5, weather_noise(at1, 1.6, 61u), coarse_seen) * 0.6 + lerp(0.5, weather_noise(at1, 0.8, 63u), fine_seen) * 0.4;
    // (Two unlike patterns halfway averaged are calmer: scaled back to one's spread.)
    const float spread = lerp(1.0, rsqrt(max((1.0 - w) * (1.0 - w) + w * w, 0.5)), running);
    const float noise = 0.5 + (lerp(n0, n1, w) - 0.5) * spread;
    // (Two halves summed: each about half as spread; scaled back to one's.)
    return saturate(0.5 + ((crest - 0.5) * 0.4 + (noise - 0.5) * 1.2) * 1.15);
}

// White water's lumps drawn out along fast water in streaks, `stretch` times as long as wide: three taps along
// the flow, averaged (not the noise's frame stretched: that frame, about the far wrapped origin, threw the samples
// metres away at the least turn of the flow, and froth round rocks and in eddies flickered).
float streaked_lumps(float crest, float2 at, float2 flow, float stretch, float footprint, bool placed) {
    float lumps = white_lumps(crest, at, flow, footprint, placed);
    const float speed = length(flow);
    if (stretch > 1.05 && speed > 1e-3) {
        const float2 step = (flow / speed) * (0.6 * (stretch - 1.0)); // (metres; the coarse cell 1.6 m)
        const float ahead = white_lumps(crest, at + step, flow, footprint, placed);
        const float behind = white_lumps(crest, at - step, flow, footprint, placed);
        // (Three partly alike samples averaged are calmer: scaled back towards one's spread as they part.)
        const float apart = saturate((stretch - 1.0) / 2.0);
        lumps = saturate(0.5 + ((lumps + ahead + behind) / 3.0 - 0.5) * lerp(1.0, 1.5, apart));
    }
    return lumps;
}

// Value noise over a river's own place (`at`: metres down it, across it), cells `cell` metres long and wide;
// down the river it wraps at k_course_period, as the place does.
float course_noise(float2 at, float2 cell, uint seed) {
    const float2 v = at / cell;
    const float2 i = floor(v);
    const float2 u = v - i;
    const float2 w = u * u * (3.0 - 2.0 * u);
    const int period = int(k_course_period / cell.x);
    const int2 a = int2(i);
    const uint x0 = uint(((a.x % period) + period) % period);
    const uint x1 = uint((((a.x + 1) % period) + period) % period);
    const uint y0 = uint(a.y + 4096);
    const uint y1 = y0 + 1u;
    const float n00 = weather_unit(uint3(x0, y0, seed));
    const float n10 = weather_unit(uint3(x1, y0, seed));
    const float n01 = weather_unit(uint3(x0, y1, seed));
    const float n11 = weather_unit(uint3(x1, y1, seed));
    return lerp(lerp(n00, n10, w.x), lerp(n01, n11, w.x), w.y);
}

// A river's own place carried down it at `speed`, twice: from two starts half a turn of the surf's clock apart
// (xy and zw; the second's pattern another: shifted), and how much of the second shows (w). (The surf's clock,
// k_surf_period, not the waves' k_flow_period: down its own course a river's speed is one, so nothing shears in
// 6 s, and in the 2 s a pattern 8 m long moved less than its length before it faded: PC water_rivers1, the foam
// came and went where it lay and never drifted.)
float4 course_carried(float2 place, float speed, out float second) {
    const float t0 = saturate(push.surf_clock / k_surf_period);
    const float t1 = frac(t0 + 0.5);
    second = abs(2.0 * t0 - 1.0);
    return float4(place.x - speed * ((t0 - 0.5) * k_surf_period), place.y,
                  place.x - speed * ((t1 - 0.5) * k_surf_period) + 37.0, place.y + 5.3);
}

// Two unlike patterns (0 to 1 about a half) cross-faded, `second` of the second: halfway averaged they are
// calmer, so scaled back to one's spread, times `gain`.
float course_faded(float n0, float n1, float second, float gain) {
    return saturate(0.5 + (lerp(n0, n1, second) - 0.5) * rsqrt(max((1.0 - second) * (1.0 - second) + second * second, 0.5)) * gain);
}

// A river's foam on its own course at `place` (metres down it, across it), carried down it at `speed`: x its
// froth (0 to 1 about a half, as white_lumps'), y the patches it gathers in (the same), z its lace (0 to 1: by 1
// a thin line of foam, where the froth's two coarsest octaves cross their middle). The place is first pushed
// about by a slow noise (k_course_warp metres: metres along, a metre or so across) and a finer one, so the
// froth's cells (k_froth_cell and its halves to an eighth) lie in bent, drawn-out wisps and no two alike; each
// octave is smoothed to its mean as the pixel outgrows it, the lace to a half.
// (Value noise laid straight down the course, long thin cells and their halves, drew a hatched grid of blades
// and blotches, and what slides along its own length is not seen to move: PC water_rivers1 to 3. Lumps a few
// times longer than wide, bent, are seen drifting.)
// `more` is what drawing it through its cells needs besides (froth_cells, froth_drawn).
struct FrothMore {
    float2 octaves;  // the froth's middling octave, and its finest two
    float4 lies;     // where in the foam's pattern it lies, in both of the places it is carried from
    float second;    // the second's share
};
float3 course_foam(float2 place, float speed, float footprint, out FrothMore more) {
    float2 octaves[2];
    float2 lies[2];
    float second;
    const float4 at = course_carried(place, speed, second);
    const float4 seen = saturate(2.0 - footprint / (float4(1.0, 0.5, 0.25, 0.125) * k_froth_cell.y));
    const float patch_seen = saturate(2.0 - footprint / k_froth_patch.y);
    float froth[2];
    float patch[2];
    float lace[2];
    for (uint k = 0u; k < 2u; ++k) {
        const float2 p = k == 0u ? at.xy : at.zw;
        const float fine = course_noise(p, float2(2.0, 1.0), 73u) - 0.5;
        const float2 q = p + k_course_warp * float2(course_noise(p, float2(8.0, 4.0), 71u) - 0.5 + 0.3 * fine,
                                                    course_noise(p, float2(8.0, 4.0), 75u) - 0.5 - 0.3 * fine);
        // (An octave the pixel has outgrown is its mean: not worked out.)
        const float o0 = seen.x > 0.0 ? lerp(0.5, course_noise(q, k_froth_cell, 93u), seen.x) : 0.5;
        const float o1 = seen.y > 0.0 ? lerp(0.5, course_noise(q + float2(0.0, 3.1), 0.5 * k_froth_cell, 95u), seen.y) : 0.5;
        const float o2 = seen.z > 0.0 ? lerp(0.5, course_noise(q + float2(0.0, 6.2), 0.25 * k_froth_cell, 97u), seen.z) : 0.5;
        const float o3 = seen.w > 0.0 ? lerp(0.5, course_noise(q + float2(0.0, 9.3), 0.125 * k_froth_cell, 99u), seen.w) : 0.5;
        octaves[k] = float2(o1, 0.5 * (o2 + o3));
        lies[k] = p + k_course_cells_bend * (q - p);
        froth[k] = o0 * 0.4 + o1 * 0.27 + o2 * 0.19 + o3 * 0.14;
        patch[k] = lerp(0.5, course_noise(q, k_froth_patch, 91u), patch_seen);
        lace[k] = 1.0 - abs(2.0 * (0.6 * o0 + 0.4 * o1) - 1.0);
    }
    more.octaves = float2(course_faded(octaves[0].x, octaves[1].x, second, 1.0), course_faded(octaves[0].y, octaves[1].y, second, 1.0));
    more.lies = float4(lies[0], lies[1]);
    more.second = second;
    return float3(course_faded(froth[0], froth[1], second, 1.3), course_faded(patch[0], patch[1], second, 1.2),
                  lerp(0.5, lerp(lace[0], lace[1], second), seen.x * seen.y));
}

// Leaves and twigs afloat at `place` (metres: down a river's course as they are carried, and across it; on still
// water the ground's), which repeats every `period` metres along x (`period_y` along y; 0: never): how much of
// the pixel one covers (w) and its colour. `share`: of the squares that hold one where they gather. A pixel is
// `across` metres wide on the water and `away` metres long down `view` (the way looked, in `place`'s axes: a unit
// vector). They gather in patches `patch` metres long and wide. `turned`: radians they have turned since (each its own way, a whole number of times a period).
float4 litter_here(float2 place, float period, float period_y, float share, float2 patch, float2 view, float across, float away, float turned) {
    const float2 at = place / k_litter_cell;
    int2 cell = int2(floor(at));
    const float2 inside = (at - float2(cell)) * k_litter_cell;
    const int around = int(period / k_litter_cell + 0.5);
    cell.x = ((cell.x % around) + around) % around;
    if (period_y > 0.0) {
        const int up = int(period_y / k_litter_cell + 0.5);
        cell.y = ((cell.y % up) + up) % up;
    }
    const uint3 key = uint3(uint(cell.x), uint(cell.y + 4096), 131u);
    const float unit = weather_unit(key);
    if (unit >= share) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    // (By the square's own middle, all of a leaf alike: by each pixel's, a leaf was cut where the patch ended.)
    const float2 centre = (float2(cell) + 0.5) * k_litter_cell;
    const float gather = period_y > 0.0 ? weather_noise(centre, patch.x, 133u) : course_noise(centre, patch, 133u);
    const float there = saturate((share * gather - unit) / 0.03);
    if (there <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    const uint h = weather_hash(key + uint3(0u, 0u, 1u));
    const uint g = weather_hash(key + uint3(0u, 0u, 2u));
    const float kind = float(h & 0xffu) / 255.0;
    const float size = float((h >> 8u) & 0xffu) / 255.0;
    const bool twig = kind > 0.8;
    // (Half its length; and it lies wholly inside its square, however it is turned.)
    const float half_long = twig ? lerp(0.06, 0.16, size) : lerp(0.028, 0.055, size);
    const float room = k_litter_cell - 2.0 * half_long;
    const float2 middle = half_long + room * float2(float((h >> 16u) & 0xffu), float(h >> 24u)) / 255.0;
    const float angle = 6.2831853 * float(g & 0xffu) / 255.0 + (((g >> 8u) & 1u) != 0u ? turned : -turned);
    float s, c;
    sincos(angle, s, c);
    const float2 off = inside - middle;
    const float2 q = float2(dot(off, float2(c, s)), dot(off, float2(-s, c)));
    const float2 way = float2(dot(view, float2(c, s)), dot(view, float2(-s, c)));
    // The pixel's reach along it and across it.
    const float2 reach = sqrt(across * across * way.yx * way.yx + away * away * way * way);
    const float u = q.x / half_long;
    float half_wide;
    if (twig) {
        // (A bent stick, thinner to its end, with one side shoot.)
        half_wide = lerp(0.006, 0.003, saturate(0.5 + 0.5 * u));
    } else {
        // (A leaf: widest behind its middle, drawn out to its tip, on its stalk.)
        const float blade = saturate((u + 0.7) / 1.7);
        half_wide = max(half_long * lerp(0.4, 0.62, float((g >> 9u) & 0xffu) / 255.0) * 2.1 * blade * (1.0 - blade) * (1.35 - 0.7 * blade), 0.0015);
    }
    const float bent = twig ? 0.12 * half_long * (u * u - 0.5) * (((g >> 17u) & 1u) != 0u ? 1.0 : -1.0) : 0.0;
    float beside = abs(q.y - bent);
    if (twig) {
        const float shoot = q.x - 0.1 * half_long;
        if (shoot > 0.0 && shoot < 0.45 * half_long) {
            beside = min(beside, abs(q.y - bent - 0.7 * shoot) + 0.002);
        }
    }
    // (What of the pixel lies on it, each way: thinner than the pixel it covers its share, never a pixel wide line that
    // comes and goes.)
    const float2 pixel = max(reach, 1e-4);
    const float side = saturate((min(beside + 0.5 * pixel.y, half_wide) - max(beside - 0.5 * pixel.y, -half_wide)) / pixel.y);
    const float ends = saturate((min(q.x + 0.5 * pixel.x, half_long) - max(q.x - 0.5 * pixel.x, -half_long)) / pixel.x);
    const float cover = side * ends * there;
    if (cover <= 0.0) {
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float3 color = float3(0.10, 0.065, 0.04); // (wet bark)
    if (!twig) {
        const float hue = float((g >> 18u) & 0xffu) / 255.0;
        color = hue < 0.4 ? float3(0.17, 0.09, 0.035) : (hue < 0.7 ? float3(0.42, 0.27, 0.05) : (hue < 0.85 ? float3(0.27, 0.075, 0.03) : float3(0.11, 0.15, 0.035)));
        // (Its rib paler, its rim darker: as much as the pixel shows of them.)
        color *= lerp(1.0, 0.75 + 0.5 * saturate(1.0 - beside / max(0.12 * half_wide, 1e-4)) + 0.25 * saturate(1.0 - beside / half_wide), saturate(1.5 - reach.y / max(half_wide, 1e-4)));
    }
    return float4(color * (0.75 + 0.5 * float(g >> 26u) / 63.0), cover);
}

// How much of the water at `at` (the ground place; `from_eye` camera-relative) lily pads may cover, by the rafts they
// grow in and how deep it is there under the surface at `level` (camera-relative): none where the ground is not known.
float lily_room(WaterBed bed, float2 at, float2 from_eye, float level) {
    const float raft = smoothstep(0.42, 0.62, 0.7 * weather_noise(at, 8.0, 141u) + 0.3 * weather_noise(at, 2.0, 142u));
    float ground;
    float2 rise;
    if (raft <= 0.0 || !bed_ground(bed, from_eye, ground, rise)) {
        return 0.0;
    }
    const float deep = level - ground;
    return raft * smoothstep(k_lily_deep.x, k_lily_deep.y, deep) * (1.0 - smoothstep(k_lily_deep.z, k_lily_deep.w, deep));
}
// Lily pads on still water at `p` (camera-relative; `at` its ground place): how much of the pixel they cover (w) and
// their colour. The pixel as litter_here's.
float4 lilies_here(WaterBed bed, float2 at, float3 p, float amount, float2 view, float across, float away) {
    // (Past where a pixel shows them, as much green as there would be.)
    const float far = smoothstep(0.12, 0.35, away);
    float4 mean = float4(0.0, 0.0, 0.0, 0.0);
    if (far > 0.0) {
        mean = float4(0.055, 0.10, 0.025, 0.85 * k_lily_covers * amount * lily_room(bed, at, p.xz, p.y));
        if (far >= 1.0) {
            return mean;
        }
    }
    // (Every other row half a square on: in line they showed as rows.)
    float2 v = at / k_lily_cell;
    v.x += (int(floor(v.y)) & 1) != 0 ? 0.5 : 0.0;
    const float2 i = floor(v);
    const float2 inside = (v - i) * k_lily_cell;
    const int period = int(k_weather_wrap / k_lily_cell + 0.5);
    const int2 cell = ((int2(i) % period) + period) % period;
    const uint3 key = uint3(uint(cell.x), uint(cell.y), 143u);
    const uint h = weather_hash(key);
    const uint g = weather_hash(key + uint3(0u, 0u, 1u));
    const float unit = float(h & 0xffu) / 256.0;
    const float share = amount;
    float4 pad = float4(0.0, 0.0, 0.0, 0.0);
    if (unit < share) {
        const float full = lerp(0.085, 0.175, sqrt(float((h >> 8u) & 0xffu) / 255.0));
        const float room = k_lily_cell - 2.0 * full - 0.02;
        const float2 middle = full + 0.01 + room * float2(float((h >> 16u) & 0xffu), float(h >> 24u)) / 255.0;
        const float2 off = inside - middle;
        const float r = length(off);
        // (Small young ones at a raft's edge.)
        const float there = r < full * 1.03 + away ? saturate((lily_room(bed, at - off, p.xz - off, p.y) * share - unit) / 0.12) : 0.0;
        const float radius = full * lerp(0.4, 1.0, there);
        const float away_way = r > 1e-4 ? dot(view, off / r) : 1.0;
        const float away_part = away_way * away_way;
        const float wide = sqrt(across * across + (away * away - across * across) * away_part);
        const float angle = atan2(off.y, off.x) - 6.2831853 * float(g & 0xffu) / 255.0;
        const float turned = abs(frac(angle / 6.2831853 + 0.5) - 0.5) * 6.2831853; // (from its cleft, 0 to pi)
        // (Round, its rim a little wavy, cleft to its middle.)
        const float rim = radius * (1.0 + 0.025 * sin(angle * 5.0 + 6.0 * unit) - 0.04 * exp(-turned * 4.0));
        float cover = saturate((min(r + 0.5 * wide, rim) - max(r - 0.5 * wide, -rim)) / max(wide, 1e-4));
        // (A wedge alone: behind its middle the pad is whole.)
        const float cleft = max(r * sin(min(turned, 1.5707963)) - (0.012 + 0.1 * r), -r * cos(turned));
        cover *= saturate(cleft / max(wide, 1e-4) + 0.5);
        cover *= saturate(there * 6.0);
        // Green, some yellowed or red at the rim; its veins paler, running out from the middle; darker where it is wet
        // at the edge.
        const float aged = float((g >> 8u) & 0xffu) / 255.0;
        float3 color = lerp(float3(0.045, 0.105, 0.02), float3(0.085, 0.14, 0.03), float((g >> 16u) & 0xffu) / 255.0);
        color = lerp(color, float3(0.20, 0.16, 0.035), aged > 0.88 ? 0.7 : 0.0);
        color = lerp(color, float3(0.13, 0.05, 0.03), (aged < 0.3 ? 0.8 : 0.25) * smoothstep(0.8, 1.0, r / rim));
        const float shown = saturate(1.5 - wide / 0.02);
        const float vein = pow(abs(cos(angle * 6.0)), 24.0) * (1.0 - smoothstep(0.6, 0.95, r / rim));
        color *= 1.0 + shown * (0.35 * vein - 0.12 * smoothstep(0.0, 0.05, r) + 0.08);
        pad = float4(color, cover);
    }
    return float4(lerp(pad.rgb, mean.rgb, far), lerp(pad.w, mean.w, far));
}

// A strand of foam on running water at `at` (metres down the river, across it, where it is carried): 0 to 1. The
// current draws foam out into long threads that run with it and join here and there.
// (The froth's lace drawn as it is was a net of even outlines round its lumps, as if inked, PC water_place10. And it
// was drawn from the two patterns the current carries once they were blended: halfway from one to the other half of
// it was gone, so every few seconds a river's lines faded and came back. Each has its own now.)
// (Where a pixel is wider than a strand it is drawn wider and as much fainter: as much foam as there is, at any
// distance, up to where the river carries it evenly, k_line_share.)
float foam_strand(float2 at, float footprint) {
    const float n = 0.6 * course_noise(at, k_strand_cell, 101u) + 0.4 * course_noise(at + float2(0.0, 4.4), k_strand_cell * float2(0.25, 0.5), 103u);
    const float wide = clamp(5.0 * footprint, 1.0 - k_strand_at, 0.8);
    const float t = saturate(1.0 - abs(2.0 * n - 1.0) / wide);
    return t * t * (3.0 - 2.0 * t) * ((1.0 - k_strand_at) / wide);
}

// The foam's own pattern (foam_cells') where a river's froth lies, carried with it: its lace (x) and body's shade
// (y). It is read in the place bent by k_course_cells_bend of the froth's bend alone (sheared by all of it the
// cells smear), at two sizes, drawn out along the current and turned a little so the two never line up; along
// the river both repeat a whole number of times in k_course_period, so neither has a seam where it wraps.
float2 froth_cells(WaterChop c, FrothMore more, float footprint) {
    Texture2D<float4> pattern = read_texture(c.foam);
    SamplerState wrap = get_sampler(k_sampler_linear_wrap);
    const bool pictures = (c.on & 16u) != 0u;
    // (The pictures' levels are two finer for the same footprint: the same sight of them, level.y below.)
    const float finer = pictures ? 2.0 : 0.0;
    const float2 raw = log2(max(footprint, 1e-4) * k_chop_samples / k_course_cells);
    const float2 level = clamp(raw, 0.0, 7.0);
    if (level.y >= 4.0) {
        return float2(k_froth_lace, 0.877); // (far off, its means: nothing read)
    }
    const float2 read = clamp(raw + finer, 0.0, 7.0 + finer);
    float2 cells[2];
    [unroll]
    for (uint k = 0u; k < 2u; ++k) {
        const float2 lies = k == 0u ? more.lies.xy : more.lies.zw;
        const float3 fine = pattern.SampleLevel(wrap, float2(lies.x * (224.0 / k_course_period), lies.y / k_course_cells.x), read.x).xyz;
        const float3 wide = pattern.SampleLevel(wrap, float2(lies.x * (103.0 / k_course_period) + 0.05 * lies.y,
                                                             lies.x * (23.0 / k_course_period) + lies.y / k_course_cells.y), read.y).xyz;
        // (The most of three reads averages about k_froth_lace, but their coarse levels' means are half that:
        // brought to it as the levels lose the strands, or thin foam would halve with distance.)
        // (The pictures': white water's own streaks and clots at the larger size, broken up by the smaller
        // read's; both average a half, so their product as weighed here does too.)
        const float most = pictures ? saturate(wide.z * (0.5 + fine.z)) : max(0.85 * fine.x, max(wide.x, 0.9 * wide.z));
        // (A picture's levels keep its mean: only its last sight is eased to the far value.)
        const float lace = lerp(most, k_froth_lace, pictures ? saturate((level.y - 2.5) / 1.5) : saturate((level.y - 1.0) / 3.0));
        cells[k] = float2(lace, 0.5 * (fine.y + wide.y));
    }
    return lerp(cells[0], cells[1], more.second);
}

// `amount` of a river's foam (0 to 1) drawn through its `cells` (froth_cells) and `octaves` (FrothMore's): x how white the water is,
// y how much of the light that white gives back. As the amount grows, first the lace along the cells' walls with
// milky water between (the bubbles still under the surface), then the cells fill in; whole foam is lumpy and
// shaded by its lumps and bubbles, with nothing of the lace left in it.
// (Drawn from noise alone, river foam was smooth smears close up: PC water_ocean11.)
float2 froth_drawn(float amount, float2 cells, float2 octaves) {
    const float web = cells.x * smoothstep(0.03, 0.35, amount) * (0.55 + 0.45 * amount);
    const float fill = amount > 0.0 ? smoothstep(0.25, 0.75, amount + (cells.x - 0.35) * 0.3 + (octaves.y - 0.5) * 0.5) : 0.0;
    const float milk = k_froth_milk * smoothstep(0.1, 0.7, amount);
    const float shade = 0.72 + 0.65 * (octaves.x - 0.5) + 0.6 * (octaves.y - 0.5) + (cells.y - 0.75) + 0.2 * (1.0 - fill);
    return float2(max(max(web, 0.92 * fill), milk), clamp(shade, 0.35, 1.05));
}

// Foam lying on still water at `place` (x wrapped at the course's period): course_foam's froth (x) and lace
// (y) from one pattern that stays as it is (course_foam's two, cross-faded on the surf's clock, re-form where
// they lie every few seconds), and how much of the pattern a pixel `footprint` wide still shows (z).
float3 lying_foam(float2 place, float footprint) {
    const float4 seen = saturate(2.0 - footprint / (float4(1.0, 0.5, 0.25, 0.125) * k_froth_cell.y));
    const float fine = course_noise(place, float2(2.0, 1.0), 73u) - 0.5;
    const float2 q = place + k_course_warp * float2(course_noise(place, float2(8.0, 4.0), 71u) - 0.5 + 0.3 * fine,
                                                    course_noise(place, float2(8.0, 4.0), 75u) - 0.5 - 0.3 * fine);
    // (An octave the pixel has outgrown is its mean: not worked out.)
    const float o0 = seen.x > 0.0 ? lerp(0.5, course_noise(q, k_froth_cell, 93u), seen.x) : 0.5;
    const float o1 = seen.y > 0.0 ? lerp(0.5, course_noise(q + float2(0.0, 3.1), 0.5 * k_froth_cell, 95u), seen.y) : 0.5;
    const float o2 = seen.z > 0.0 ? lerp(0.5, course_noise(q + float2(0.0, 6.2), 0.25 * k_froth_cell, 97u), seen.z) : 0.5;
    const float o3 = seen.w > 0.0 ? lerp(0.5, course_noise(q + float2(0.0, 9.3), 0.125 * k_froth_cell, 99u), seen.w) : 0.5;
    const float froth = saturate(0.5 + (o0 * 0.4 + o1 * 0.27 + o2 * 0.19 + o3 * 0.14 - 0.5) * 1.3);
    return float3(froth, lerp(0.5, 1.0 - abs(2.0 * (0.6 * o0 + 0.4 * o1) - 1.0), seen.x * seen.y), seen.x);
}

// Noise over a fall's sheet at `x` metres across where the water left the lip at `left` seconds: streaks `across`
// metres wide, `rows` of them one after another in k_surf_period (so it runs on without a jump where the clock
// starts over); its mean where a pixel `wide` has outgrown them.
float sheet_streaks(float x, float left, float across, int rows, float wide, uint seed) {
    const float seen = saturate(2.0 - wide / (0.5 * across));
    if (seen <= 0.0) {
        return 0.5;
    }
    const float2 v = float2(x / across, left * (float(rows) / k_surf_period));
    const float2 i = floor(v);
    const float2 u = v - i;
    const float2 w = u * u * (3.0 - 2.0 * u);
    const uint x0 = uint(int(i.x) + 4096);
    const uint y0 = uint(((int(i.y) % rows) + rows) % rows);
    const uint y1 = (y0 + 1u) % uint(rows);
    const float n00 = weather_unit(uint3(x0, y0, seed));
    const float n10 = weather_unit(uint3(x0 + 1u, y0, seed));
    const float n01 = weather_unit(uint3(x0, y1, seed));
    const float n11 = weather_unit(uint3(x0 + 1u, y1, seed));
    return lerp(0.5, lerp(lerp(n00, n10, w.x), lerp(n01, n11, w.x), w.y), seen);
}

// A fall's sheet's pattern where the water `across` metres from its left edge left the lip at `left` seconds
// (of the surf's clock) and has fallen for `fallen`, `side` of it (0 left, 1 right), a pixel `wide` metres there.
// Each 0 to 1 about a half.
struct SheetPattern {
    float strand; // the strands it parts into
    float clump;  // the clumps they gather in
    float lumps;  // the lumps of white water those are made of, tumbling down
    float fine;   // the threads inside them, down to a few centimetres
    float edge;   // how far its edge has drawn in
};
SheetPattern sheet_pattern(float across, float left, float fallen, float side, bool by_edge, float wide) {
    SheetPattern o;
    // (Strands swing a little sideways as they fall: straight down, they read as a comb's teeth.)
    const float loose = saturate(fallen * 1.2);
    const float x = across + (sheet_streaks(across, left, 1.6, 12, wide, 81u) - 0.5) * (0.5 * loose) +
                    (sheet_streaks(across, left, 0.5, 27, wide, 82u) - 0.5) * (0.14 * loose);
    o.strand = sheet_streaks(x, left, k_strand_across, k_strand_rows, wide, 83u);
    o.clump = sheet_streaks(across + 17.0, left, k_clump_across, k_clump_rows, wide, 85u);
    o.lumps = sheet_streaks(x + 9.0, left, 0.45, 46, wide, 86u);
    o.fine = 0.4 * sheet_streaks(x + 3.1, left, 0.16, 18, wide, 88u) + 0.35 * sheet_streaks(x + 7.7, left, 0.075, 25, wide, 89u) +
             0.25 * sheet_streaks(x + 1.3, left, 0.035, 38, wide, 90u);
    // (Only near enough to an edge for it to matter: the middle of a wide fall pays nothing for it.)
    o.edge = by_edge ? sheet_streaks(side * 9.0 + 3.0, left, 1.0, 8, 0.0, 87u) : 0.5;
    return o;
}

// How a river's water breaks up as it runs down a step or a steep stretch, `across` metres from its left bank and
// `along` metres down its course (wrapped at k_course_period), a pixel `wide` metres: x how much of it is white,
// y how much light that white gives back. Threads and strands drawn out down the drop and gathered in clumps, dark
// clear tongues of water between them, all running down at k_drop_speed (a whole number of the clock's periods in
// the course's, so no seam where either wraps).
// (Of round lumps, two phases averaged, every step of a brook was one flat white slab: PC water_streams1.)
float2 drop_drawn(float across, float along, float wide) {
    const float left = push.surf_clock - along / k_drop_speed;
    const float x = across + (sheet_streaks(across, left, 1.6, 8, wide, 101u) - 0.5) * 0.5 +
                    (sheet_streaks(across, left, 0.5, 14, wide, 102u) - 0.5) * 0.16;
    const float clump = sheet_streaks(across + 17.0, left, 1.3, 5, wide, 103u);
    const float strand = sheet_streaks(x, left, 0.4, 9, wide, 104u);
    const float lumps = sheet_streaks(x + 9.0, left, 0.5, 24, wide, 105u);
    const float fine = 0.4 * sheet_streaks(x + 3.1, left, 0.16, 18, wide, 106u) + 0.35 * sheet_streaks(x + 7.7, left, 0.075, 30, wide, 107u) +
                       0.25 * sheet_streaks(x + 1.3, left, 0.035, 45, wide, 108u);
    const float mixed = 0.5 + (clump - 0.5) * 0.75 + (strand - 0.5) * 0.45 + (lumps - 0.5) * 0.35 + (fine - 0.5) * 0.8;
    const float cut = 0.5 + (0.5 - k_drop_white) * 0.8;
    const float white = max(smoothstep(cut - 0.17, cut + 0.17, mixed), 0.55 * smoothstep(0.3, 0.7, fine + 0.35 * (mixed - 0.5)));
    // (Past where a pixel holds the clumps: their mean.)
    const float seen = saturate(2.0 - wide / 0.65);
    return float2(lerp(k_drop_mean, white, seen),
                  lerp(0.8, clamp(0.82 + 0.4 * (lumps - 0.5) + 0.75 * (fine - 0.5) + 0.3 * (mixed - 0.5), 0.4, 1.1), seen));
}

// The waves' normal on running water: carried `flow` (m/s) downstream
// from two starts half a period apart, each faded out as it starts again
// (a flow map's two phases; the second shifted so the two differ), the
// blend's slopes and crests scaled back to one sum's spread (two unlike
// patterns halfway averaged would be calmer); the blend comes in as the
// water starts to run. Still water's as it is.
float3 flowing_normal(float2 xz, float2 flow, float footprint, float scale, out float crest) {
    const float speed = length(flow);
    if (speed < 1e-3) {
        return wave_normal(xz, footprint, scale, crest);
    }
    const float t0 = saturate(push.flow_clock / k_flow_period);
    const float t1 = frac(t0 + 0.5);
    const float w = abs(2.0 * t0 - 1.0); // the second's share: all of it as the first starts again
    // (Slower than 0.1 m/s the two phases come together into still water's
    // waves, never seen as either starts again.)
    // (Coming apart over the first 1.5 m/s: over 0.1 m/s the pattern jumped metres within a hand's width at
    // the edge of a plume, where its current starts, a rim drawn round it.)
    const float running = smoothstep(0.0, 1.5, speed);
    const float2 xz0 = xz - flow * ((t0 - 0.5) * k_flow_period);
    const float2 xz1 = xz - flow * ((t1 - 0.5) * k_flow_period) + float2(3.7, -2.3) * running;
    ByteAddressBuffer b = read_buffer(push.data);
    float2 slope0 = float2(0.0, 0.0);
    float2 slope1 = float2(0.0, 0.0);
    float height0 = 0.0;
    float height1 = 0.0;
    float total = 0.0;
    [loop]
    for (uint i = 0; i < push.wave_count; ++i) {
        const uint at = push.waves_offset + i * 32u;
        const float4 wave = asfloat(b.Load4(at));
        const float phase = asfloat(b.Load(at + 16u));
        const float wavelength = 6.2831853 / wave.z;
        const float seen = saturate(wavelength / max(footprint * 4.0, 1e-6) - 1.0);
        total += 1.0;
        if (seen <= 0.0) {
            continue; // (too short for the pixel: nothing of it)
        }
        const float theta0 = wave.z * dot(wave.xy, xz0) + phase;
        const float theta1 = wave.z * dot(wave.xy, xz1) + phase;
        const float a = wave.w * scale * seen;
        slope0 += wave.xy * (a * cos(theta0));
        slope1 += wave.xy * (a * cos(theta1));
        height0 += seen * sin(theta0);
        height1 += seen * sin(theta1);
    }
    const float spread = lerp(1.0, rsqrt(max((1.0 - w) * (1.0 - w) + w * w, 0.5)), running);
    const float2 slope = (slope0 * (1.0 - w) + slope1 * w) * spread;
    const float height = (height0 * (1.0 - w) + height1 * w) * spread;
    crest = saturate(0.5 + 0.5 * height / max(total * 0.5, 1.0));
    return normalize(float3(-slope.x, 1.0, -slope.y));
}

// How far (along the view, scaled as the ray's: the depth's near / d) the
// scene lies at a pixel: 3e38 where nothing was drawn.
float scene_scale(Frame f, Texture2D<float> depth, int2 px) {
    const float d = depth.Load(int3(px, 0));
    return d > 0.0 ? f.near_plane / d : 3.0e38;
}

// A highlight's share (GGX, height-correlated Smith) of light from `l`
// seen from `to_eye` off a surface with normal `n`, `alpha` wide.
float water_highlight(float3 n, float3 to_eye, float3 l, float n_dot_v, float alpha) {
    const float3 h = safe_normalize(l + to_eye, n);
    const float n_dot_l = saturate(dot(n, l));
    const float n_dot_h = saturate(dot(n, h));
    const float a2 = alpha * alpha;
    const float dd = n_dot_h * n_dot_h * (a2 - 1.0) + 1.0;
    const float ggx = a2 / max(3.14159265 * dd * dd, 1e-7);
    const float vis = 0.5 / max(n_dot_l * sqrt(n_dot_v * n_dot_v * (1.0 - a2) + a2) +
                                    n_dot_v * sqrt(n_dot_l * n_dot_l * (1.0 - a2) + a2), 1e-5);
    return ggx * vis * n_dot_l;
}

// The lamps' highlights on the water (the lamps listed in the pixel's
// cluster, as resolve.slang's local_lighting), widened by each lamp's size,
// times Fresnel; shadowed as the surface would be.
float3 lamp_highlights(Extras e, Frame f, float2 position, float3 p, float view_z, float3 n, float3 to_eye,
                       float n_dot_v, float alpha) {
    float3 sum = float3(0.0, 0.0, 0.0);
    if (e.local.count == 0u) {
        return sum;
    }
    ByteAddressBuffer b = read_buffer(e.local.buffer);
    const uint2 listed = light_cluster(e.local, b, position, f.width, f.height, view_z);
    [loop] for (uint i = 0; i < listed.y; ++i) {
        const uint index = b.Load(e.local.entries + (listed.x + i) * 4u);
        const LocalLight lamp = load_light(b, e.local.lights + index * k_light_bytes);
        const float3 to_light = lamp.position - p;
        const float d2 = dot(to_light, to_light);
        if (d2 >= lamp.range * lamp.range || d2 < 1e-8 || !light_boxed_in(lamp, to_light)) {
            continue;
        }
        const float inv_d = rsqrt(d2);
        const float3 l = to_light * inv_d;
        float falloff = light_falloff(lamp, to_light, l);
        if (falloff <= 0.0 || dot(n, l) <= 0.0) {
            continue;
        }
        if (lamp.shadow != 0u && e.local.atlas_on != 0u) {
            falloff *= light_shadow(e.local, b, lamp, p, float3(0.0, 1.0, 0.0), view_z * 2.0 / max(f.p11 * f.height, 1e-6));
        }
        const float wide = saturate(alpha + lamp.source_radius * inv_d * 0.5);
        const float v_dot_h = saturate(dot(to_eye, safe_normalize(l + to_eye, n)));
        const float fresnel = k_water_f0 + (1.0 - k_water_f0) * pow(1.0 - v_dot_h, 5.0);
        sum += lamp.color * (water_highlight(n, to_eye, l, n_dot_v, wide) * fresnel * falloff);
    }
    return sum;
}

// The lamps' light on foam (Lambert, over pi).
float3 lamp_diffuse(Extras e, Frame f, float2 position, float3 p, float view_z, float3 n) {
    float3 sum = float3(0.0, 0.0, 0.0);
    if (e.local.count == 0u) {
        return sum;
    }
    ByteAddressBuffer b = read_buffer(e.local.buffer);
    const uint2 listed = light_cluster(e.local, b, position, f.width, f.height, view_z);
    [loop] for (uint i = 0; i < listed.y; ++i) {
        const uint index = b.Load(e.local.entries + (listed.x + i) * 4u);
        const LocalLight lamp = load_light(b, e.local.lights + index * k_light_bytes);
        const float3 to_light = lamp.position - p;
        const float d2 = dot(to_light, to_light);
        if (d2 >= lamp.range * lamp.range || d2 < 1e-8 || !light_boxed_in(lamp, to_light)) {
            continue;
        }
        const float3 l = to_light * rsqrt(d2);
        const float falloff = light_falloff(lamp, to_light, l);
        sum += lamp.color * (falloff * saturate(dot(n, l)) * 0.31830989);
    }
    return sum;
}

// The sun's light under water comes down in shafts: the little waves over it gather it here and thin it there,
// and each beam runs straight down the bent sun's way. What that adds to (or takes from) the water's even light
// along a view `length` metres long from `start_depth` under the surface; `source`: the sun's part of it
// (water_source's). All the beams run toward one point, the sun as it is seen from under water, so they are
// looked up where they are: on round walls about that line through the eye, one at each of k_shaft_walls metres.
// A beam's strength is the same all down it, so on a wall it is one straight streak, however far or steep, with
// no steps along the view to show (sampled at set distances instead, the sheets between them showed as ripples),
// and it depends on the angle round that line alone: worked out once a frame (water.cpp's water_shaft_beams).
static const uint k_shaft_wall_count = 8u;
static const float k_shaft_walls[8] = {0.35, 0.6, 1.0, 1.6, 2.5, 3.9, 6.0, 9.0}; // metres from the line (water.h's)
static const uint k_shaft_angles = 256u;    // (water.h's)
static const float k_shaft_thick = 1.35;    // of its distance: how much of the view each wall stands for (and some: the eye picks beams out more than this sees them)
static const float k_shaft_fade = 14.0;     // metres down the beams have blurred into each other by
float3 sun_shafts(Look look, float3 source, float3 sigma, float start_depth, float length, float3 v, float3 l, uint beams, uint shadows_on, Extras e) {
    const float3 t = refract(-l, float3(0.0, 1.0, 0.0), 1.0 / 1.33); // the way the light goes
    const float mu = -dot(v, t);                                      // 1: looking up at the sun
    const float across = sqrt(max(1.0 - mu * mu, 1e-5));
    ByteAddressBuffer b = read_buffer(push.data);
    // The view's angle round the line, and how the waves bend at the surface on each wall there.
    const float3 side = normalize(cross(t, float3(0.0, 0.0, 1.0)));
    const float turns = frac(atan2(dot(v, cross(t, side)), dot(v, side) + 1e-9) / 6.2831853) * float(k_shaft_angles);
    const uint at_a = beams + (uint(turns) % k_shaft_angles) * 32u, at_b = beams + ((uint(turns) + 1u) % k_shaft_angles) * 32u;
    const float4 near_bends = lerp(asfloat(b.Load4(at_a)), asfloat(b.Load4(at_b)), frac(turns));
    const float4 far_bends = lerp(asfloat(b.Load4(at_a + 16u)), asfloat(b.Load4(at_b + 16u)), frac(turns));
    float3 sum = float3(0.0, 0.0, 0.0);
    float lit = 1.0;
    [loop]
    for (uint i = 0u; i < k_shaft_wall_count; ++i) {
        const float s = k_shaft_walls[i] / across;
        const float3 q = v * s;
        const float depth = start_depth - q.y;
        // (Coming in over a third of its distance before what is seen there, and at the surface.)
        const float there = saturate((length - s) / (0.35 * s)) * saturate(depth / 0.3);
        const float3 dimmed = exp(-sigma * (s + max(depth, 0.0)));
        const float left = max(dimmed.x, max(dimmed.y, dimmed.z));
        if (there <= 0.0 || left < 0.01) {
            break; // (the walls after it lie farther, or over the surface too)
        }
        // (Every other wall's shade stands for the next one's.)
        if (shadows_on != 0u && (i & 1u) == 0u) {
            lit = sun_in_air(e.shadows, q, max(0.05 * s, 0.1)); // (a point in the water, no surface of its own)
        }
        const float bend = i < 4u ? near_bends[i] : far_bends[i - 4u];
        const float gathered = min(1.0 / max(abs(1.0 - min(depth, 3.0) * (1.0 - 1.0 / 1.33) * k_caustic_ripples * bend), 0.35), 2.8) - 1.0;
        sum += dimmed * (gathered * there * lit * saturate(left / 0.01 - 1.0) * exp(-depth / k_shaft_fade) * k_shaft_walls[i] * k_shaft_thick / across);
    }
    // Water throws the sun's light on ahead far more than back (Henyey-Greenstein, 0.7).
    const float ahead = 0.51 / pow(max(1.49 - 1.4 * mu, 1e-3), 1.5) * 0.25;
    // (None right at the sun, where no wall is near enough to be under the water: a disc with a hard edge.)
    return source * sigma * sum * ((1.0 + 12.0 * ahead) * saturate(look.waves) * saturate(3.0 * across - 0.35));
}

// What drifts in any water: specks of silt and life, each a point the light catches. They hang in cells of the
// world about shells round the eye (k_speck_shells), each shell's fading in and out as the eye moves, swaying a
// hand's breadth with the surf's clock. `light`: what falls on them at the surface. A pixel never shows less
// than its own width of one, so much fainter.
static const float k_speck_shells[6] = {0.45, 0.8, 1.4, 2.3, 3.6, 5.5};
static const float k_speck_cells[6] = {0.125, 0.25, 0.25, 0.5, 0.5, 1.0}; // (powers of two: they go into the place's wrap)
float3 drifting_specks(float3 place, float3 light, float3 sigma, float start_depth, float length, float3 v, float pixel, float amount) {
    float3 sum = float3(0.0, 0.0, 0.0);
    [loop]
    for (uint i = 0u; i < 6u; ++i) {
        const float cell = k_speck_cells[i];
        const float3 in_cells = (v * k_speck_shells[i] + place) / cell;
        const float3 id = floor(in_cells);
        const uint3 key = uint3(int3(id)) & (uint(k_weather_wrap / cell) - 1u);
        const float3 h = float3(weather_unit(uint3(key.xy, key.z * 8u + 1u)), weather_unit(uint3(key.xy, key.z * 8u + 2u)),
                                weather_unit(uint3(key.xy, key.z * 8u + 3u)));
        const float2 g = float2(weather_unit(uint3(key.xy, key.z * 8u + 4u)), weather_unit(uint3(key.xy, key.z * 8u + 5u)));
        if (g.x >= amount) {
            continue;
        }
        const float turn = 6.2831853 * (push.surf_clock / k_surf_period + h.x);
        const float3 sway = float3(sin(turn), 0.5 * cos(turn + 6.2831853 * h.y), cos(turn)) * (0.06 * cell);
        const float3 to = (id * cell - place) + (0.2 + 0.6 * h) * cell + sway; // (in this order: 4 km from the wrap's start a float is as coarse as a speck)
        const float along = dot(to, v);
        const float off = sqrt(max(dot(to - v * along, to - v * along), 0.0));
        const float size = 0.0008 + 0.0022 * g.y * g.y * g.y; // metres
        const float wide = max(size, 0.75 * pixel * along);
        // (Gone by where the shell passes on into the next cell, too: or one vanished whole as the eye moved.)
        const float3 inside = min(in_cells - id, 1.0 - (in_cells - id));
        const float shown = saturate(1.5 - off / wide) * saturate(7.0 * min(inside.x, min(inside.y, inside.z))) * (size / wide) * saturate(2.0 - 2.0 * abs(along - k_speck_shells[i]) / (0.45 * cell)) *
                            saturate((length - along) * 20.0) * saturate((start_depth - to.y) * 20.0);
        if (along > 0.0 && shown > 0.0) {
            sum += exp(-sigma * (along + max(start_depth - to.y, 0.0))) * shown;
        }
    }
    return light * sum;
}

// The water between the camera and a point `distance` metres out along
// `v` (from the camera), over `color` there: where this pixel's near plane
// is under the camera's water (FrameInput::underwater), from the near
// plane on (the view stays under the surface that far: the caller's).
float3 under_camera_water(Frame f, float3 color, float3 v, float distance, float3 ray) {
    if (push.under_on == 0u) {
        return color;
    }
    const float level = under_level_at(ray.xz * f.near_plane);
    if (ray.y * f.near_plane >= level) {
        return color;
    }
    const Look look = load_look(push.under_look);
    const float3 sigma = water_extinction(look);
    const float start = f.near_plane * length(ray);
    const float length_through = max(distance - start, 0.0);
    float3 through = water_glow(water_source(f, look, 1.0), sigma, level - v.y * start, length_through, v.y);
    const WaterChop c = load_chop();
    const float3 l = f.sun_direction.xyz;
    const float start_depth = level; // (over the eye: the near plane is centimetres from it)
    if (push.extras_on != 0u && (c.shafts > 0.0 || c.specks > 0.0)) {
        const Extras e = load_extras(push.extras, push.extras_offset);
        const float3 sun = f.sun_light.rgb * (saturate(l.y) * 0.31830989);
        float open = l.y > 0.02 ? 1.0 : 0.0;
        if (open > 0.0 && e.sky_on != 0u) {
            open = cloud_shadow(load_sky(e.sky_params, e.sky_params_offset), float3(0.0, 0.0, 0.0));
        }
        if (c.shafts > 0.0 && c.shaft_beams != 0u && open > 0.0) {
            const float3 shafts = sun_shafts(look, look.color * sun * open, sigma, start_depth, distance, v, l, c.shaft_beams, 1u, e) * c.shafts;
            // (The brightest beam nears so many times the haze it stands in, the darkest gap 0.6 under it, both
            // gently: cut off there, the gaps were flat patches with hard edges.)
            const float3 most = through * select(shafts > 0.0, 2.5 * max(c.shafts, 1.0), 0.6) + 1e-6;
            through += shafts / (1.0 + abs(shafts) / most);
        }
        if (c.specks > 0.0) {
            const float pixel = 2.0 / max(f.p11 * f.height, 1e-6);
            const float mu = dot(v, l);
            if (open > 0.0) {
                open *= sun_in_air(e.shadows, v * min(1.5, 0.5 * distance), 0.3); // (as shaded as the water before the eye)
            }
            const float3 falls = ambient_light(f, float3(0.0, 1.0, 0.0)) * 0.2 + sun * (open * (0.12 + 0.36 / pow(max(1.36 - 1.2 * mu, 1e-3), 1.5)));
            // (The murkier the water, the more hangs in it.)
            through += drifting_specks(e.grime_place, falls, sigma, start_depth, distance, v, pixel, saturate(c.specks * (0.35 + 3.0 * look.turbidity)));
        }
    }
    return color * exp(-sigma * length_through) + through;
}

// The surface seen from below (`v` heading up, `n` the waves' normal, up).
float3 shade_below(Frame f, bool screen_on, bool sky_on, Sky sky, Look look, float3 n, float3 p, float distance, float3 v,
                   float footprint, Texture2D<float> depth, Texture2D<float4> light) {
    const float3 down = -n;
    // Out into the air (Snell, 1.33 to 1), unless it is all reflected.
    const float3 t = refract(v, down, 1.33);
    float fresnel = 1.0;
    float3 above = float3(0.0, 0.0, 0.0);
    if (dot(t, t) > 1e-8) {
        const float cos_t = saturate(dot(t, n));
        fresnel = k_water_f0 + (1.0 - k_water_f0) * pow(1.0 - cos_t, 5.0);
        const float3 t_up = normalize(float3(t.x, max(t.y, 0.01), t.z));
        above = sky_on ? clouded_sky(sky, sample_sky(sky, t_up) + aurora_mirrored(sky, t_up), ambient_light(f, float3(0.0, 1.0, 0.0))) : ambient_light(f, t_up);
        // What the screen shows that way (as if far), where that lies above the water.
        const float4 far_clip = to_clip(f, p + t_up * 1.0e4);
        if (far_clip.w > 1e-4) {
            const float2 uv = far_clip.xy / far_clip.w * float2(0.5, -0.5) + 0.5;
            if (all(uv >= 0.0) && all(uv < 1.0)) {
                const int2 px = int2(uv * float2(f.width, f.height));
                const float d = depth.Load(int3(px, 0));
                const float3 q = pixel_ray(f, float2(px) + 0.5) * (d > 0.0 ? f.near_plane / d : 1.0e6);
                if (q.y > p.y) {
                    above = light.Load(int3(px, 0)).rgb;
                }
            }
        }
    }
    // Beyond the window the water under it mirrored: its own light, seen
    // down from the surface into water as deep as it goes.
    const float3 r = reflect(v, down);
    const float3 source = water_source(f, look, 1.0);
    const float3 sigma = water_extinction(look);
    float3 mirrored = water_glow(source, sigma, 0.0, 1.0e4, min(r.y, 0.0));
    // What the screen shows along the mirror (a pool's floor), through the
    // water back to the surface.
    int2 hit_px = int2(0, 0);
    float trust = 0.0;
    if (screen_on && fresnel > 0.0 &&
        screen_ray(f, depth, p - float3(0.0, 2.0 * footprint * max(v.y, 0.05), 0.0), r, hit_px, trust) && trust > 0.0) {
        const float d = depth.Load(int3(hit_px, 0));
        if (d > 0.0) {
            const float3 q = pixel_ray(f, float2(hit_px) + 0.5) * (f.near_plane / d);
            const float along = length(q - p);
            const float3 seen = light.Load(int3(hit_px, 0)).rgb * exp(-sigma * along) +
                                water_glow(source, sigma, 0.0, along, min(r.y, 0.0));
            mirrored = lerp(mirrored, seen, trust);
        }
    }
    const float3 color = above * (1.0 - fresnel) + mirrored * fresnel;
    // (`p` is on the view: its ray is p over its view-space depth.)
    const float own_view_z = -dot(f.view_rows[2].xyz, p);
    const float3 shown = under_camera_water(f, color, v, distance, p / max(own_view_z, 1e-6));
    return min(max(shown, float3(0.0, 0.0, 0.0)), float3(60000.0, 60000.0, 60000.0));
}

// The sea's ice at a place. `share`: how much of the sea about it is ice, 0 to 1 (sea_ice_share).
struct SeaIce {
    float cover;  // how much of the pixel is ice (floes, pancakes)
    float height; // metres over the water
    float snow;   // how white that ice is with snow and frost, 0 to 1
    float slush;  // how thick the grease ice is on the water between, 0 to 1
    float off;    // metres from here to the nearest wide or middling floe (0 on it; a lot: none near)
};

// How much of the sea about `at` (metres, the world's, wrapped as the sky's) is ice: bands and open water
// where it is part frozen, more where it lies fast to the shore (`fast`: vs_main's). `along`: metres a pixel
// spans along the view (noise finer than that: its mean).
float sea_ice_share(float ice, float2 at, float fast, float along) {
    const float uneven = (weather_noise(at, 128.0, 61u) - 0.5) * 0.5 * saturate(2.0 - along / 32.0) +
                         (weather_noise(at, 32.0, 62u) - 0.5) * 0.15 * saturate(2.0 - along / 8.0);
    return saturate(ice + uneven * min(1.0, 4.0 * ice * (1.0 - ice)) + fast * saturate(ice * 4.0));
}

// The even share of the water it covers (fitted to the pattern).
float sea_ice_mean(float share) { return 0.95 * smoothstep(0.05, 0.85, share); }

// How a pixel lies over the ice: `across` and `along` the ways it spans the view's width and depth (metres,
// each a vector over the ground).
struct IcePixel {
    float2 across;
    float2 along;
    float soft;   // metres an edge is drawn over
    float3 far;   // how far wide floes, middling ones and pancakes are too small for it (1: their even share)
};

IcePixel ice_pixel(float3 v, float distance, float width) {
    IcePixel o;
    const float flat = length(v.xz);
    const float2 way = flat > 1e-4 ? v.xz / flat : float2(1.0, 0.0);
    // (Each its own true width, not the one footprint evened: floes seen at a low angle were read far finer
    // than the pixel is deep, and crawled as the eye moved.)
    const float deep = min(width / max(abs(v.y), 1e-3), 256.0);
    o.across = float2(-way.y, way.x) * width;
    o.along = way * deep;
    o.soft = max(max(sqrt(width * deep), 0.35 * deep), 0.06);
    o.far = saturate(float3(deep / 12.0, deep / 4.0, deep / 1.0) - 1.0);
    return o;
}

// The ice itself: wide floes, middling ones between them, pancakes in the open water left, each there from
// its own share up, their leads narrowing as the sea closes. `clump` and `rough`: two noises of the place,
// the same over a pixel's three reads for its slope.
// `bend`: metres the pattern is read off to the side there (sea_ice_bend).
SeaIce sea_ice_at(WaterChop c, float2 place, float2 bend, float share, IcePixel px, float clump, float rough) {
    const float2 at = place + bend;
    SamplerState wrap = get_sampler(k_sampler_anisotropic_wrap);
    const float4 floes = read_texture(c.sea_ice.x).SampleGrad(wrap, at / k_floe_tile, px.across / k_floe_tile, px.along / k_floe_tile);
    const float4 cakes = read_texture(c.sea_ice.y).SampleGrad(wrap, at / k_cake_tile, px.across / k_cake_tile, px.along / k_cake_tile);
    const float open = 1.0 - share;
    const float ragged = cakes.w - 0.5;
    // Each floe there or not (its own number against the share), and metres in from its edge. (On its way it
    // is worn back from its edges, not seen through: it grows in as the sea freezes.)
    const float wide = saturate((0.85 * smoothstep(0.2, 1.0, share) - floes.x) * 20.0);
    const float middle = saturate((0.95 * smoothstep(0.05, 0.95, share) - floes.z) * 20.0);
    const float near_share = share + (clump - 0.5) * 0.7 * min(1.0, 4.0 * open);
    const float cake = saturate((1.1 * smoothstep(-0.05, 1.0, near_share) * smoothstep(0.0, 0.12, share) - cakes.x) * 12.0);
    const float in_wide = floes.y * k_floe_edge + 0.5 * ragged - 0.45 - 4.5 * open - k_floe_edge * (1.0 - wide);
    const float in_middle = floes.w * k_block_edge + 0.35 * ragged - 0.35 - 2.4 * open - k_block_edge * (1.0 - middle);
    const float in_cake = cakes.y + 0.1 * ragged - 0.06 - 0.3 * open - (1.0 - cake);
    // (Those too small for the pixel: their even share of the water left between the larger, fitted to the pattern.)
    const float off = min(-in_wide, -in_middle);
    const float cover_wide = lerp(saturate(in_wide / px.soft + 0.5), 0.85 * smoothstep(0.3, 1.08, share), px.far.x);
    const float cover_middle = (1.0 - cover_wide) * lerp(saturate(in_middle / px.soft + 0.5) * saturate(-in_wide / 0.6),
                                                         0.64 * smoothstep(0.15, 0.95, share), px.far.y);
    const float floe = cover_wide + cover_middle;
    const float cover_cake = (1.0 - floe) * lerp(saturate(in_cake / px.soft + 0.5) * saturate(off / 0.35),
                                                 0.6 * smoothstep(0.0, 0.95, share) * (1.0 - 0.5 * smoothstep(0.85, 1.0, share)), px.far.z);
    // Its top: rising from its edges, snow drifted over it, pancakes with their raised rims, and where wide
    // floes were pressed together a ridge of broken blocks.
    // (Far off no more than the drifts' mean: they repeat every k_cake_tile, and lay as a grid to the horizon, PC water_cold1.)
    const float drift = lerp(cakes.z, 0.5, px.far.y) - 0.35;
    const float ridge_at = in_wide - 1.1;
    const float ridge = exp(-ridge_at * ridge_at) * smoothstep(0.6, 0.95, share) * smoothstep(0.35, 0.65, rough);
    float blocks = 0.0;
    [branch] if (ridge > 0.01 && px.far.x < 1.0) {
        // (The pancakes' cells once more, turned and under half as big: blocks a metre wide, each tipped up to a height of
        // its own. A turn and size that still repeat with the pattern's square.)
        const float2 turned = float2(2.0 * at.x + at.y, 2.0 * at.y - at.x);
        const float2 block = read_texture(c.sea_ice.y).SampleGrad(wrap, turned / k_cake_tile,
                                                                  float2(2.0 * px.across.x + px.across.y, 2.0 * px.across.y - px.across.x) / k_cake_tile,
                                                                  float2(2.0 * px.along.x + px.along.y, 2.0 * px.along.y - px.along.x) / k_cake_tile).xy;
        blocks = (ridge - 0.01) * (0.1 + 0.95 * block.x * saturate(4.0 * block.y) + 0.15 * cakes.w);
    }
    const float rim = max(in_cake, 0.0);
    SeaIce o;
    o.height = (1.0 - px.far.x) * cover_wide * (0.32 * (1.0 - exp(-4.0 * max(in_wide, 0.0))) + 0.35 * drift + blocks) +
               (1.0 - px.far.y) * cover_middle * (0.22 * (1.0 - exp(-5.0 * max(in_middle, 0.0))) + 0.25 * drift) +
               (1.0 - px.far.z) * cover_cake * (0.09 * (1.0 - exp(-12.0 * rim)) + 0.05 * exp(-70.0 * rim * rim) + 0.05 * ragged);
    o.cover = floe + cover_cake;
    const float white = floe * saturate(0.81 + 1.2 * drift) + cover_cake * lerp(0.35 + 0.35 * exp(-45.0 * rim * rim), 0.42, px.far.z);
    o.snow = white / max(o.cover, 1e-3);
    o.slush = max(smoothstep(0.05, 0.6, share) * (0.35 + 0.65 * cakes.w) * 0.8, smoothstep(0.9, 1.0, share));
    o.off = lerp(max(off, 0.0), 9.0, px.far.y);
    return o;
}

// How far off to the side the ice's pattern is read at a place: up to some 90 m, bending over half a kilometre, so
// its squares stand in no rows seen from high up.
float2 sea_ice_bend(float2 at) {
    return 150.0 * (float2(weather_noise(at, 512.0, 101u), weather_noise(at, 512.0, 102u)) - 0.5) +
           24.0 * (float2(weather_noise(at, 128.0, 103u), weather_noise(at, 128.0, 104u)) - 0.5);
}

// Sea smoke along the view `v` to the water at `p` (`at`: that place in the world), `distance` metres off, a
// pixel `along` metres deep there: how much of the water it hides. Wisps carried on the wind, each living
// k_smoke_period seconds (two sets, half a life apart, one fading in as the other goes, so nothing jumps).
float sea_smoke(Sky s, float2 at, float3 v, float distance, float along) {
    const float in_it = min(distance, k_smoke_top / max(-v.y, 1e-3));
    // (Read where the view is half way down through it.)
    const float2 mid = at - v.xz * (0.5 * min(in_it, 40.0));
    // (Far off, where a pixel holds many: their mean.)
    const float2 seen = saturate(2.0 - along / float2(8.0, 2.0));
    float wisps = 0.0;
    if (seen.x > 0.0) {
        for (uint k = 0u; k < 2u; ++k) {
            const float lives = s.time / k_smoke_period + 0.5 * float(k);
            const float life = frac(lives);
            // (Another place of the noise each life, or the same wisps came round again every one; the count of
            // lives starts again with the sky's clock, where this set or that is faded out.)
            const uint born = uint(floor(lives)) % k_smoke_lives;
            const float2 q = mid - s.wind * (0.35 * (life - 0.5) * k_smoke_period) + float2(float(born * 37u % 128u), float(born * 59u % 128u)) * 32.0;
            const float set = 0.5 + (weather_noise(q, 16.0, 63u + k) - 0.5) * 0.55 +
                              (seen.y > 0.0 ? (weather_noise(q, 4.0, 65u + k) - 0.5) * 0.45 * seen.y : 0.0);
            wisps += set * (1.0 - abs(2.0 * life - 1.0));
        }
    }
    const float thick = lerp(0.35, smoothstep(0.35, 0.8, wisps), seen.x);
    return k_smoke_most * (1.0 - exp(-s.sea_smoke * k_smoke_thick * thick * in_it));
}

// (Tested before it is shaded: it counts what it sees of the water in a buffer, and a pixel that writes one is
// shaded whole and only then tested unless told so. What it discards is behind the scene: any sea farther there is too.)
[earlydepthstencil]
[shader("pixel")]
float4 ps_main(WaterVaryings i) : SV_Target {
    const Frame f = load_frame(push.frame, push.frame_offset);
    const int2 pixel = int2(i.position.xy);
    Texture2D<float> depth = read_texture_float(push.depth);
    Texture2D<float4> light = read_texture(push.light);
    const float scene_d = depth.Load(int3(pixel, 0));
    // How the bed's depth (straight down) changes from pixel to pixel, for
    // the surf (worked out before any pixel leaves: neighbours' differences).
    float bed_change;
    float bed_up; // how level what is under the water is (0: a wall)
    {
        const float here = length(i.world);
        const float view_z = max(-dot(f.view_rows[2].xyz, i.world), 1e-6);
        const float scene_z = scene_d > 0.0 ? min(f.near_plane / scene_d, 1.0e6) : 1.0e6;
        const float bed_here = min(max(scene_z - view_z, 0.0) * (here / view_z) * max(-i.world.y / max(here, 1e-6), 0.0), 1.0e4);
        bed_change = length(float2(ddx(bed_here), ddy(bed_here)));
        const float3 bed_place = i.world * (scene_z / view_z);
        const float3 bed_faces = cross(ddx(bed_place), ddy(bed_place));
        bed_up = abs(bed_faces.y) / max(length(bed_faces), 1e-12);
    }
    // Behind what shading drew here: not seen.
    if (scene_d > (by_depth() ? i.position.z / k_by_depth : i.position.z)) {
        discard;
    }
    // (The lips' drawing: only what lies on a lip.)
    const bool lip_drawn = push.sea_on == 2u;
    if (lip_drawn && i.lip.w > 0.001) {
        discard;
    }
    const float3 p = i.world;
    const float distance = length(p);
    const float3 v = p / max(distance, 1e-6); // from the camera
    const Look look = load_look(i.look & k_look_mask);
    // A fall's sheet: how much of the pixel its water covers (`veil`: whole at the lip, strands and veils
    // lower down, its edges drawn in raggedly), its froth's pattern, and how white (the lip glassy).
    // (Worked out before anything else is: a pixel none of it covers is left as it was drawn, at no more cost.)
    const bool sheet = i.fall.z > 0.0;
    // (A river's plume thins out to nothing over the sea, and a river over its plume at its mouth.)
    float veil = i.shown;
    if (veil <= 0.004) {
        discard;
        return float4(0.0, 0.0, 0.0, 0.0);
    }
    float sheet_lumps = 0.5;
    float sheet_white = 1.0;
    float sheet_broken = 0.0;
    float sheet_shade = 1.0;
    if (sheet) {
        const float fallen = i.fall.y;
        const float broken = saturate((fallen - k_sheet_glassy) / k_sheet_break);
        sheet_broken = broken;
        const float steep = length(i.slope);
        const float3 sheet_n = normalize(float3(-i.slope.x, 1.0, -i.slope.y));
        const float wide = distance * 2.0 / max(f.p11 * f.height, 1e-6) / max(abs(dot(v, sheet_n)), 0.05);
        const float side = i.fall.x * 2.0 > i.fall.z ? 1.0 : 0.0;
        const float left = push.surf_clock - fallen;
        const float air = saturate((steep - k_sheet_rock) / k_sheet_rock);
        const float ragged = min(k_sheet_ragged * i.fall.z, k_sheet_ragged_most) * broken * lerp(0.6, 1.0, air);
        const float from_edge = min(i.fall.x, i.fall.z - i.fall.x);
        const bool by_edge = from_edge < 1.6 * ragged + 0.5 * max(wide, 0.03);
        SheetPattern pattern = sheet_pattern(i.fall.x, left, fallen, side, by_edge, wide);
        const float strand_seen = saturate(2.0 - wide / (0.5 * k_strand_across));
        const float clump_seen = saturate(2.0 - wide / (0.5 * k_clump_across));
        // (Of the strands and clumps alone it was a smooth curtain with a few broad stripes: PC water_light1.)
        const float mixed = 0.5 + (pattern.clump - 0.5) * 0.6 + (pattern.strand - 0.5) * 0.45 +
                            (pattern.lumps - 0.5) * (0.45 * broken) + (pattern.fine - 0.5) * 0.8;
        // In the air it breaks up (a faster river's fall stays fuller to its foot); running down rock it
        // stays nearly whole (told by how steep it is there: sheer in the air, k_sheet_rock or less on rock).
        const float least = lerp(k_sheet_on_rock, lerp(k_sheet_thin, k_sheet_full, saturate(length(i.flow) / k_sheet_fast)), air);
        const float cover = lerp(1.0, least, broken);
        // (Over the lip the cut lies below all the pattern reaches: no holes in it there.)
        const float cut = lerp(-0.85, 0.5 + (0.5 - cover) * 0.8, saturate(broken * 3.0));
        // (The cut's edge at least a pixel wide on the pattern: finer, it shimmers.)
        const float soft = max(0.17, wide * (1.05 * strand_seen / k_strand_across + 1.2 * clump_seen / k_clump_across));
        // (Past where a pixel holds many strands: their share of it, even.)
        // (Behind and between the clumps hangs thinner water, threads and drops.)
        const float threads = 0.6 * broken * smoothstep(0.25, 0.7, pattern.fine + 0.35 * (mixed - 0.5));
        veil = lerp(cover + 0.13 * broken * (1.0 - cover), max(smoothstep(cut - soft, cut + soft, mixed), threads), clump_seen);
        const float inset = ragged * saturate(pattern.edge * 1.2 + (pattern.strand - 0.5) * 0.8);
        // (At its own side the sheet ends as its triangles do; drawn in, it fades over a pixel or so.)
        veil *= inset > 1e-4 ? saturate((from_edge - inset) / max(max(wide, 0.03), 0.4 * inset) + 0.5) : 1.0;
        sheet_lumps = saturate(0.5 + (mixed - 0.5) * 1.6);
        // Its lumps and threads shade each other: the light its white gives back.
        // (Far off, the mean of what the water covers: brighter than the pattern's own.)
        sheet_shade = clamp(lerp(0.9, 0.8, clump_seen) + 0.4 * (pattern.lumps - 0.5) * broken + 0.75 * (pattern.fine - 0.5) + 0.3 * (mixed - 0.5), 0.4, 1.1);
        sheet_white = max(smoothstep(0.0, k_sheet_glassy + 0.5 * k_sheet_break, fallen), 0.1);
        if (veil <= 0.004) {
            discard;
            return float4(0.0, 0.0, 0.0, 0.0);
        }
    }
    // How the surface lies: a river's slope, the swell's.
    float2 lean = i.slope;
    float giant_white = 0.0; // a giant wave's white water here, and how much of it only lace lying on the sea
    float giant_laced = 0.0;
    float2 giant_lean = float2(0.0, 0.0); // its white water's lumps' slopes
    if ((i.look & k_swell_bit) != 0u) {
        lean += swell_at(i.world.xz, look.waves).slope * i.shoal;
        // (A breaker's own face, or its lip's fall.)
        lean = lip_drawn ? i.breaker.xy : lean + i.breaker.xy;
        const uint giants = giant_count();
        const float footprint_at = distance * 2.0 / max(f.p11 * f.height, 1e-6);
        for (uint n = 0u; n < giants; ++n) {
            const GiantHere big = giant_at(n, i.chop.xy, k_swell_mesh * length(i.chop.xy) + 0.02);
            if (!big.on) {
                continue;
            }
            if (!lip_drawn) {
                lean += big.dir * big.along;
                if (big.broken > 0.01) { // (its lumps' own slopes, over a step the pixel can show)
                    const float step = max(0.3, footprint_at);
                    const float here = giant_lumps(big, big.ahead, big.across, 2.0 * footprint_at);
                    const float2 lumps = float2(giant_lumps(big, big.ahead + step, big.across, 2.0 * footprint_at),
                                                giant_lumps(big, big.ahead, big.across + step, 2.0 * footprint_at)) - here;
                    giant_lean += clamp((big.dir * lumps.x + float2(-big.dir.y, big.dir.x) * lumps.y) / step, -1.5, 1.5);
                }
            }
            // Its white: a cap along the crest as it is about to break, then all of its front from its foot over its
            // crest, and a wide field of foam it leaves behind it, thinning. Its lip: torn white from half way out.
            const float from_crest = big.ahead / big.front;
            const float cap = smoothstep(0.75, 1.0, big.standing) * exp(-16.0 * from_crest * from_crest) * 0.8;
            const float front = big.broken * smoothstep(3.0, 2.2, from_crest) * smoothstep(-0.6, 0.0, from_crest);
            const float trail = big.broken * exp(min(big.ahead, 0.0) / (0.35 * big.whole)) * step(big.ahead, 0.0);
            const float torn = lip_drawn && big.thrown < 1.0 ? smoothstep(0.35, 0.8, i.lip.y + 0.3 * i.lip.z) : 0.0;
            giant_white = max(giant_white, max(max(cap, torn), max(front, 0.95 * trail)) * saturate(big.tall));
            giant_laced = max(giant_laced, max(trail * (1.0 - front), cap));
        }
    }
    // Shading's extras: shadows, the voxel light, the sky, the lamps.
    const bool have = push.extras_on != 0u;
    // (Without, the frame's descriptor: read, never used.)
    const Extras e = load_extras(have ? push.extras : push.frame, have ? push.extras_offset : 0u);
    const bool sky_on = have && e.sky_on != 0u;
    const Sky sky = load_sky(have ? e.sky_params : push.frame, have ? e.sky_params_offset : 0u);
    // The camera's place wrapped at k_weather_wrap metres (what the foam's and the ripples' patterns lie by): the
    // sky's, or with no sky the extras' own (the same place: gpu::k_grime_wrap is that wrap).
    // (From the sky's alone a scene with no sky had no place, and its froth was its waves' crests, nothing else: a
    // grid of white dots down every river and over every shallow, PC water_place1 and 3.)
    const float3 camera_place = sky_on ? float3(sky.place.x, sky.place_y, sky.place.y) : (have ? e.grime_place : float3(0.0, 0.0, 0.0));
    // (For measuring what each part costs: RenderSettings::water_parts_off, a bit a part left out.)
    const uint parts_off = have ? e.water_seen_on >> 8 : 0u;
    // A pixel's width on the surface there (metres).
    const float pixel_width = distance * 2.0 / max(f.p11 * f.height, 1e-6); // (across the view)
    const float footprint = pixel_width / max(abs(v.y), 0.05);
    // What stands in the water parts its current, raises and dips its
    // surface, and froths round it (obstacles_here). (Its height's slope
    // worked out over a pixel or so: finer than the pixel, aliasing.)
    float2 flow = i.flow;
    float obstacle_foam = 0.0;
    float2 parted_lean = float2(0.0, 0.0);
    if ((parts_off & k_off_obstacles) == 0u) {
        const ObstaclesHere parted = obstacles_here(p, max(footprint, 0.01));
        if (parted.any) {
            flow += parted.flow;
            parted_lean = parted.slope / sqrt(1.0 + dot(parted.slope, parted.slope)); // (as steep as 1 in 1 at most)
            lean += parted_lean;
            obstacle_foam = parted.foam;
        }
    }
    // (Nor is a lump of white water that leans away the surface seen from below.)
    parted_lean += giant_lean;
    lean += giant_lean;
    // Running water: rougher the faster it runs, and in rapids.
    const float speed = length(flow);
    const float rapids = saturate(i.rapids);
    // The surface as it lies, without the standing waves below: what is under or over it, how deep the bed, where
    // its edge is. (With them a wave's far face passed for the surface seen from below, 7 m off and on; the
    // bed's shift lost them; and each face drew the shore's edge up the banks in stripes. Nor with the dip beside a
    // rock: its far side, steeper than the look, passed for the surface seen from below, a clear oval with a hard
    // rim each side of every rock in a fast river, PC water_rivers6.)
    const float2 lie = lean - parted_lean;
    // Standing waves: where a river runs fast or breaks into rapids, trains of waves that stay where they are
    // while the water runs through them, in patches, their crests bowed; laid out along the river's course.
    // Their length is the speed's (2 pi v^2 / g), made of the two lengths about it that go a whole number of
    // times into the course's period (powers of two of a metre), blended: a length taken from the speed itself
    // changed across the channel, and every step of it jumped the phase by the place down the course, tearing
    // the waves. Their faces lean the surface along the flow; their crests carry the white (`stand_crest`).
    const bool coursed = i.course.z > 0.5 && !sheet;
    float stand_crest = 0.0;
    {
        const float standing = have ? saturate(max(rapids * 3.0, (speed - k_stand_from) / 1.5)) * saturate(2.0 - length(i.slope) / 0.3) : 0.0;
        if (coursed && standing > 0.0 && speed > 1e-3 && footprint < 2.0) {
            const float2 place = i.course.yx;
            const float patch = saturate((course_noise(place, k_stand_patch, 85u) - 0.4) * 2.5);
            if (patch > 0.0) {
                const float want = log2(clamp(6.2831853 * speed * speed / 9.81, 0.75, k_stand_long));
                const float lower = floor(want);
                const float share = want - lower;
                float lean_along = 0.0;
                for (uint k = 0u; k < 2u; ++k) {
                    const float waves_long = exp2(lower + float(k)); // 0.5 to 4 m
                    // (As wave_normal's: gone by a pixel a quarter of its length.)
                    const float seen = saturate(waves_long / (4.0 * footprint) - 1.0) * (k == 0u ? 1.0 - share : share);
                    if (seen > 0.0) {
                        // (Each wave a short arc, not a bar from bank to bank: its crest bowed by two
                        // noises, k_stand_bow of its length, and standing only where a third lets it, in
                        // cells two lengths long and under a metre wide. Crests straight across at one
                        // spacing were a ladder in the sky's reflection, PC water_rivers3 and 4.)
                        const float bow = course_noise(place, float2(4.0 * waves_long, 1.2), 87u + k) +
                                          0.5 * course_noise(place, float2(waves_long, 0.6), 187u + k);
                        const float arc = saturate((course_noise(place, float2(2.0 * waves_long, 0.8), 287u + k) - 0.42) * 3.0);
                        const float phase = 6.2831853 * (place.x / waves_long + k_stand_bow * bow);
                        // (The lean is the height's slope down the river: -cos; so the height is -sin, its
                        // crests where that is 1.)
                        lean_along += seen * arc * cos(phase);
                        stand_crest += seen * arc * saturate(-sin(phase) * 1.5 - 0.5);
                    }
                }
                const float amount = standing * patch;
                lean -= (flow / speed) * (k_stand_slope * amount * lean_along);
                stand_crest *= amount;
            }
        }
    }
    const float rough = saturate(0.5 * saturate(speed / k_run_rough) + rapids);
    const float scale = look.waves * (1.0 + 1.5 * rough) + rough;
    float crest = 0.5;
    // (A river's plume out on a sea, riding its swell: the sea's waves stay the sea's, not carried by the
    // plume's current. Carried, the pattern slid metres within the plume's edge, where the current starts,
    // and the plume showed as a slab with a rim on the sea, PC water_light4.)
    // A sea under the wind's chop: its slopes and the foam lying on it from the chop's fields, at the place the
    // water came from (the made-up ripples left only for what is finer than the fields' samples).
    ChopHere wind_sea;
    wind_sea.slope = float2(0.0, 0.0);
    wind_sea.pinch = 0.0;
    wind_sea.rough = 0.0;
    if (i.chop.z > 0.0 && (parts_off & k_off_chop) == 0u) {
        wind_sea = chop_at(load_chop(), i.chop.xy, footprint);
        wind_sea.slope *= i.chop.z;
        wind_sea.pinch *= i.chop.z;
        wind_sea.rough *= i.chop.z;
    }
    // Water that is no wind sea here (a lake, a river, a sea's shallows): ripples from a real sea's slopes,
    // the made-up waves left only for the longer ones.
    const WaterChop fields = load_chop();
    const float2 carried = (i.look & k_swell_bit) != 0u ? float2(0.0, 0.0) : flow;
    // (Not a sea's own water with the chop off: that is the swell's few long waves alone.)
    const bool plain_sea = (i.look & k_swell_bit) != 0u && (fields.on & 1u) == 0u;
    const float rippled = (fields.on & 2u) != 0u && !plain_sea ? 1.0 - saturate(i.chop.z) : 0.0;
    float3 n = float3(0.0, 1.0, 0.0);
    if ((parts_off & k_off_waves) == 0u) {
        n = flowing_normal(p.xz, carried, footprint,
                           scale * lerp(1.0, k_chop_ripples, saturate(i.chop.z)) * lerp(1.0, k_ripple_left, rippled), crest);
    }
    if (i.chop.z > 0.0) {
        n = normalize(n / max(n.y, 1e-3) - float3(wind_sea.slope.x, 0.0, wind_sea.slope.y));
    }
    if (rippled > 0.0 && scale > 0.0) {
        const float2 ripples = ripple_slope(fields, p.xz, camera_place.xz + p.xz, carried, footprint) *
                               (rippled * scale * lerp(k_ripple_still, k_ripple_run, saturate(length(carried) / k_ripple_full)));
        n = normalize(n / max(n.y, 1e-3) - float3(ripples.x, 0.0, ripples.y));
    }
    // What moves in the water. (Not on a face that falls: a square is read by its place alone, straight down.)
    float wake_foam = 0.0;
    float stirred = 0.0; // how much what moves in it stirs it (glowing plankton)
    if ((fields.on & 32u) != 0u && (parts_off & k_off_waves) == 0u && !sheet) {
        const float3 wake = wake_at(fields, p.xz, footprint) * saturate(2.0 - length(i.slope) / 0.4);
        n = normalize(n / max(n.y, 1e-3) - float3(wake.x, 0.0, wake.y));
        wake_foam = wake.z;
        // (Foam most of all; a wave's face only where it is steep, and never as bright: by the slope alone every ring
        // of a splash was a clean band of neon, PC water_place16.)
        stirred = saturate(wake.z + min(1.5 * max(length(wake.xy) - 0.12, 0.0), 0.4));
    }
    // Rain's rings where the sky is open over the water (the cover map's
    // shelter, where it is made; push.rain is 0 with the sky's weather off
    // or rain not drawn falling).
    const bool weather = have; // (the patterns by the camera's place: with or without a sky)
    const float2 at = camera_place.xz + p.xz; // the ground place (with the sky's parameters)
    float rain_fine = 0.0;
    float rain_here = 0.0;
    if (sky_on && push.rain > 0.0) {
        rain_here = push.rain * open_sky_for(sky, p, float3(0.0, 1.0, 0.0), true);
        // (On running water they would ride its flow: faster than half a
        // metre a second, the rain only roughens it.)
        const float2 rings = rain_rings(at, rain_here, push.rain_clock, footprint, rain_fine) * saturate(1.0 - speed / 0.5);
        n = normalize(n / max(n.y, 1e-3) - float3(rings.x, 0.0, rings.y));
    }
    // Leaning as the surface does (its slope and the waves', added).
    if (any(lean != float2(0.0, 0.0))) {
        n = normalize(n / max(n.y, 1e-3) - float3(lean.x, 0.0, lean.y));
    }
    // (A lip is one sheet, seen from either side.)
    if (lip_drawn && dot(v, n) > 0.0) {
        n = -n;
    }
    // Ice: still water frozen over, out from the shallows (where the bed
    // is near) as Sky::ice grows, all of it at 1; never the sea (its own ice below), nor water
    // running faster than k_ice_still. Over it the surface lies flat (no
    // waves, no rain rings), snow lies in drifts on it as on the ground.
    float frozen = 0.0;
    float snowed = 0.0;
    const float3 lying = sky_on ? ground_here(sky, p.xz) : float3(0.0, 0.0, 0.0); // (wetness, snow cover, ice)
    if (lying.z > 0.0 && push.sea_on == 0u) {
        const float view_z = max(-dot(f.view_rows[2].xyz, p), 1e-6);
        const float bed_z = scene_scale(f, depth, pixel);
        const float bed_down = bed_z >= 1.0e37 ? 1.0e6 : max(bed_z - view_z, 0.0) * (distance / view_z) * max(-v.y, 0.0);
        // How deep the ice has reached (k_ice_reach at half, everywhere at 1),
        // its edge ragged over a metre or so.
        const float reach = lying.z >= 0.99999 ? 1.0e7 : k_ice_reach * lying.z / (1.0 - lying.z);
        const float ragged = weather_noise(at, 4.0, 51u) * 0.7 + weather_noise(at, 1.0, 52u) * 0.3;
        const float edge = (reach - bed_down) / (0.3 * reach + 0.2) + (ragged - 0.5) * 1.5;
        frozen = saturate(edge * 4.0) * saturate(1.0 - speed / k_ice_still) * saturate(1.0 - rapids * 4.0);
        if (frozen > 0.0) {
            const float3 flat = normalize(float3(-lie.x, 1.0, -lie.y));
            n = normalize(lerp(n, flat, frozen));
            // (As on the ground: none with snowy surfaces off, none under shelter.)
            if ((sky.weather_flags & 2u) != 0u && lying.y > 0.0) {
                snowed = snow_lies(at, lying.y, 0.0, footprint) * frozen * open_sky(sky, p, float3(0.0, 1.0, 0.0));
            }
        }
    }
    // The sea's: floes, pancakes and grease ice between them (Sky::sea_ice), riding the swell. (Not on the
    // lips of its breakers, nor its spray.)
    float slush = 0.0;       // grease ice on the water, of the pixel
    float foot = 0.0;        // a floe's foot under the water beside it
    const bool sea_iced = sky_on && sky.sea_ice > 0.0 && push.sea_on == 1u && (fields.on & 8u) != 0u;
    if (sea_iced) {
        const float view_z = max(-dot(f.view_rows[2].xyz, p), 1e-6);
        const float bed_z = scene_scale(f, depth, pixel);
        const float bed_down = bed_z >= 1.0e37 ? 1.0e6 : max(bed_z - view_z, 0.0) * (distance / view_z) * max(-v.y, 0.0);
        const IcePixel ice_px = ice_pixel(v, distance, pixel_width);
        const float share = sea_ice_share(sky.sea_ice, at, i.fast, length(ice_px.along));
        // (One of the two turned an eighth and stretched, which still repeats with the place's wrap: on the
        // grid alone the clumps stood in rows.)
        const float clump = 0.5 * weather_noise(at, 16.0, 67u) + 0.5 * weather_noise(float2(at.x + at.y, at.y - at.x), 32.0, 69u);
        const float rough_ice = weather_noise(at, 16.0, 68u);
        const float2 bend = sea_ice_bend(at);
        const SeaIce ice = sea_ice_at(fields, at, bend, share, ice_px, clump, rough_ice);
        // (Thin as the water at its edge; from below or level, what is behind says nothing of the depth.)
        // (Where it lies fast to the shore it is ice nearly to its last centimetre: a strip of open water lay
        // between the ice and the snow of the beach, PC water_cold1.)
        const float edge_in = v.y < 0.0 ? saturate(bed_down / (k_edge_depth * lerp(1.0, 0.15, saturate(2.0 * i.fast * ice.cover)))) : 1.0;
        frozen = ice.cover * edge_in;
        slush = ice.slush * (1.0 - ice.cover) * edge_in;
        foot = 0.55 * exp(-ice.off / 0.35) * (1.0 - ice.cover) * edge_in;
        // (Snow lying about whitens it; without, the frost on it alone.)
        const float white = ice.snow * lerp(0.6, 1.0, (sky.weather_flags & 2u) != 0u ? saturate(sky.snow_cover) : 0.0);
        snowed = frozen * white;
        const float e_ice = max(ice_px.soft, 0.12);
        float2 ice_slope = float2(0.0, 0.0);
        if (ice.cover > 0.0 && ice_px.far.x < 1.0) {
            ice_slope = float2(sea_ice_at(fields, at + float2(e_ice, 0.0), bend, share, ice_px, clump, rough_ice).height,
                               sea_ice_at(fields, at + float2(0.0, e_ice), bend, share, ice_px, clump, rough_ice).height);
            ice_slope = clamp((ice_slope - ice.height) / e_ice, -2.0, 2.0);
        }
        const float3 top = normalize(float3(-lie.x - ice_slope.x, 1.0, -lie.y - ice_slope.y));
        const float3 calm = normalize(float3(-lie.x, 1.0, -lie.y));
        n = normalize(lerp(lerp(n, calm, 0.8 * slush), top, frozen)); // (grease ice puts the ripples out)
    }
    // Seen from below: the eye under the surface as it lies here (a crest
    // seen from a trough is seen from above).
    if (!lip_drawn && dot(v, float3(-lie.x, 1.0, -lie.y)) > 0.0) {
        const bool screen_on = have && (e.reflect_on & 2u) != 0u;
        // (Under ice: little of the light above comes through it.)
        return float4(shade_below(f, screen_on, sky_on, sky, look, n, p, distance, v, footprint, depth, light) *
                          (1.0 - 0.8 * frozen),
                      veil);
    }
    // (The far side of the dip beside a rock, leaning away from the eye: bent back to just face it. A bright
    // crescent of nothing but mirrored sky else.)
    if (any(parted_lean != float2(0.0, 0.0))) {
        n = normalize(n - v * max(dot(n, v) + 0.1, 0.0));
    }
    const float n_dot_v = saturate(dot(n, -v));
    // Fresnel (Schlick), n 1.33.
    const float fresnel = k_water_f0 + (1.0 - k_water_f0) * pow(1.0 - n_dot_v, 5.0);
    // What lies under it, through it: the water's thickness along the view.
    const float own_view_z = -dot(f.view_rows[2].xyz, p);
    // The bed seen straight through, then where the waves' refraction
    // moves it (Snell, n 1.33: the ray bent against the surface's lean,
    // compared with still water's, which the image already shows),
    // projected back to a pixel.
    const float straight_z = scene_scale(f, depth, pixel);
    const float straight_full = straight_z >= 1.0e37 ? 1.0e6 : max(straight_z - own_view_z, 0.0) * (distance / max(own_view_z, 1e-6));
    const float straight_through = min(straight_full, k_refraction_reach);
    // (At least a little: clear water over the sky still hides it, as the
    // sky behind is light post has not exposed.)
    const float3 extinction = max(look.absorption + look.turbidity * k_scatter_per_turbidity, float3(1e-3, 1e-3, 1e-3));
    const float3 t_wavy = refract(v, n, 1.0 / 1.33);
    // (Against the surface as it lies: a sloping river's own lean is no wave.)
    const float3 t_still = refract(v, normalize(float3(-lie.x, 1.0, -lie.y)), 1.0 / 1.33);
    const float3 bed = p + v * straight_through + (t_wavy - t_still) * straight_through;
    const float4 bed_clip = to_clip(f, bed);
    int2 bent_px = pixel;
    if (bed_clip.w > 1e-4) {
        const float2 bed_uv = bed_clip.xy / bed_clip.w * float2(0.5, -0.5) + 0.5;
        const float2 size = float2(f.width, f.height);
        bent_px = int2(clamp(bed_uv * size, float2(0.0, 0.0), size - 1.0));
    }
    // (Scales along the view: the scene's, and the surface's own, as a view-space z.)
    float under_z = scene_scale(f, depth, bent_px);
    if (under_z <= own_view_z) {
        bent_px = pixel; // the bent pixel shows something above the water: the straight one
        under_z = straight_z;
    }
    // The distance through the water to what is seen (the view's slant kept).
    // (A fall's sheet is no deeper than itself, thinner as it breaks up: the rock behind shows through its lip.)
    const float through_all = under_z >= 1.0e37 ? 1.0e6 : max(under_z - own_view_z, 0.0) * (distance / max(own_view_z, 1e-6));
    const float through_water = sheet ? min(through_all, lerp(k_sheet_thick, 0.25 * k_sheet_thick, sheet_broken)) : through_all;
    // (Too deep for any of what is under it to show, a part in 4000 at the most of the clearest colour, as
    // nearly all of an open sea is: what it would show not read.)
    const bool shows_through = min(extinction.r, min(extinction.g, extinction.b)) * through_water < 8.3;
    float3 transmitted = float3(0.0, 0.0, 0.0);
    float3 seen = float3(0.0, 0.0, 0.0);
    [branch] if (shows_through) {
        transmitted = exp(-extinction * through_water);
        seen = light.Load(int3(bent_px, 0)).rgb;
    }
    // The sun (or the moon) here: its shadows and the clouds'.
    const float3 l = f.sun_direction.xyz;
    // (The 2 x 2 filter with no soft edge where there are waves: they break a shadow's edge up, and the
    // softened 3 x 3 was 0.65 ms of a screen of sea, PC water_cost2. Ice and waveless water keep the soft one.)
    const bool soft_shadow = frozen > 0.0 || look.waves <= 0.0;
    float sun = have && (parts_off & k_off_shadows) == 0u ? sun_visibility(e.shadows, p, float3(0.0, 1.0, 0.0), l, footprint * shown_pixels(f), soft_shadow, soft_shadow) : 1.0;
    if (sky_on && (parts_off & k_off_shadows) == 0u) {
        sun *= cloud_shadow(sky, p);
    }
    // The sun's light gathered by the waves on the bed seen (as lit as the surface over it).
    float gather = 1.0;
    if (shows_through && under_z < 1.0e37 && scale > 0.0 && sun > 0.0) {
        const float3 bed_point = pixel_ray(f, float2(bent_px) + 0.5) * under_z;
        const float bed_under = p.y - bed_point.y;
        const float bed_distance = length(bed_point);
        // (A pixel's width on a level bed there.)
        const float bed_footprint = bed_distance * 2.0 / max(f.p11 * f.height, 1e-6) /
                                    max(abs(bed_point.y) / max(bed_distance, 1e-6), 0.05);
        // (Not worked out under ice, nor so deep that under a hundredth of it is left.)
        if (frozen < 1.0 && bed_under < 5.0 * k_caustic_fade && (parts_off & k_off_caustics) == 0u) {
            gather = lerp(1.0, caustic(bed_point.xz, bed_under, bed_footprint, scale, l), caustic_weight(f, sun));
            gather = lerp(gather, 1.0, frozen); // (no waves on ice to gather it)
        }
    }
    // The water's own colour, lit by the sun and the sky (as a rough
    // surface would be lit under the surface), where its depth hides what is under it.
    const float3 sky_up = ambient_light(f, float3(0.0, 1.0, 0.0));
    // (The same light as from below: the water_glow along the view bent into it.)
    const float3 deep = (parts_off & k_off_glow) == 0u ? water_glow(water_source(f, look, sun), extinction, 0.0, through_water, t_still.y) : float3(0.0, 0.0, 0.0);
    // Foam where the bed comes near (how deep straight down), broken up by
    // the waves' crests.
    // (Across the surface as it lies: on a fall's face, seen level or from below, straight down was none.)
    const float bed_depth = straight_full * max(dot(-v, normalize(float3(-lie.x, 1.0, -lie.y))), 0.0);
    // (Wider beside a river the faster it runs: its banks hold the water back and churn it.)
    const float bank_depth = coursed ? lerp(k_foam_still_depth, k_foam_bank_depth, saturate((speed - 1.0) / k_foam_bank_run)) : k_foam_still_depth;
    // (As wide on a gentle shore as on a steep one: by depth alone it was a white band a metre wide where the ground
    // slopes gently into the water.)
    const float bed_slope = bed_change / max(footprint, 1e-6);
    const float shore_depth = bank_depth * clamp(bed_slope / k_foam_bank_slope, k_foam_bank_least, 1.0);
    const float shore = saturate(1.0 - bed_depth / (push.sea_on != 0u ? k_foam_depth : shore_depth));
    // The edge, lapping (with waves only; in and out at a place's own phase along the shore).
    // (k_lap_period is surf_clock's wrap: the lap runs on smoothly over it.)
    // (Its phase only where the water is shallow enough for the edge to reach.)
    const float lap = 0.5 + 0.5 * sin(6.2831853 * (push.surf_clock / k_lap_period + (bed_depth < 2.0 * k_edge_depth ? weather_noise(at, 3.0, 71u) : 0.0)));
    const float edge_depth = k_edge_depth * lerp(1.0, lerp(1.0 - k_lap, 1.0 + k_lap, lap), saturate(look.waves));
    // (Never on running white water or a steep face: a fall's foot on its rocks stays white.)
    const float steep = saturate(max(rapids * 4.0, length(lie) / 0.3));
    // (But a river's own white water runs out ragged over its bank's last centimetres, in lobes and tongues that
    // stay where they are, its white with it (`run_out`): white to its last corner a brook had the outline of its
    // mesh, straight and angular, PC water_streams2.)
    float run_out = 1.0;
    // (By its banks only: a shallow brook runs white over its whole bed. And not at a rock that stands in it,
    // where the depth seen is to the rock's face: its froth lies up against it.)
    const float wide = i.course.z - 1.0;
    const float by_bank = coursed && wide > 0.0 ? 1.0 - smoothstep(0.25, 0.5, min(i.course.x, wide - i.course.x) / (0.5 * wide)) : 0.0;
    const float ragged_by = steep * by_bank * saturate(1.0 - obstacle_foam * 4.0);
    // (And over its last quarter metre, a brook's last eighth, however deep it is there: the ground is not always as high
    // as the water where its mesh ends, and it ended in a straight line of its own, PC water_streams3.)
    const float side_deep = max(k_run_out_side, 1.4 / max(wide, 1.0));
    const float side_depth = max(min(i.course.x, wide - i.course.x), 0.0) * side_deep;
    const float ends_depth = min(bed_depth, side_depth);
    const float run_out_soft = max(k_run_out_soft, 1.5 * (side_depth < bed_depth ? footprint * side_deep : bed_change));
    if (ragged_by > 0.0 && ends_depth < k_run_out + run_out_soft) {
        // (Each octave to its mean before a pixel is half as wide as its cells: it shimmered.)
        const float2 kept = saturate(2.0 - footprint / float2(0.4, 0.125));
        const float lobes = 0.6 * lerp(0.5, weather_noise(at, 0.8, 73u), kept.x) + 0.4 * lerp(0.5, weather_noise(at, 0.25, 74u), kept.y);
        run_out = lerp(1.0, smoothstep(0.0, run_out_soft, ends_depth - k_run_out * saturate((lobes - 0.15) / 0.7)), ragged_by);
    }
    const float edge = max(smoothstep(0.0, 1.0, bed_depth / max(edge_depth, 1e-3)), steep) * run_out;
    // White water: in rapids, and where it runs fast, on the crests carried down,
    // broken up by lumps of froth carried with the flow (white_lumps: the waves'
    // few crests alone lie in a regular lattice of dots).
    // (None on still or slow water: its crests stay clear.)
    // (Under whole ice no foam shows.)
    const bool lumpy = (parts_off & k_off_froth) == 0u && (rapids > 0.0 || speed > 2.0 || (shore > 0.0 && look.waves > 0.0 && frozen < 1.0));
    // (Fast water's froth is drawn out along it in streaks, up to k_streak times as long as wide by 8 m/s: on
    // a fall round lumps saturated into one flat sheet: streaked_lumps.)
    // (On a fall's face the pattern runs down it: patterned by the ground place alone, the whole face's height
    // lay over a metre or two of it, its lumps grey smudges as tall as the fall, PC water_sandbox3. Down the face
    // the place is carried on by the height fallen (two phases of k_face_period, faded across each one's wrap,
    // so no seam; the period divides the camera height's wrap, so none there), downhill by the surface's own
    // slope (the flow turns round rocks: a 32 m lever turned by it threw the samples about), the froth falling
    // at k_face_fall_least to k_face_fall_most, streaked whatever the river's speed. The face's pattern is
    // whole and the ground's faded into it by how steep: scaling the shift by it squeezed metres of the pattern
    // into the lip's few centimetres, and slid it as the slope changed. Its pixel's width is the face's own:
    // the level ground's, seen level, blurred the pattern away past 50 m.)
    float lumps = crest;
    float3 course = float3(-1.0, 0.5, 0.5); // the river's foam here, once asked for (course_foam; x under 0: not yet)
    FrothMore more;                         // and what drawing it takes
    more.octaves = float2(0.5, 0.5);
    more.lies = float4(0.0, 0.0, 0.0, 0.0);
    more.second = 0.0;
    // (Carried at the river's own speed, not as it parts round a rock: over a metre that doubles, and carried by
    // it for seconds the pattern was sheared to stripes finer than a pixel.)
    const float course_speed = length(i.flow);
    float3 drop = float3(0.0, 1.0, 0.0);    // a river's white down a step (drop_drawn), and how much the place is of one
    float course_face = 1.0;                // how much of a face the place is, where the course's foam was asked for
    if (sheet) {
        lumps = sheet_lumps;
    } else if (lumpy) {
        // (And below a fall, past its pool: the foam left is carried off in lines along the current, not round
        // lumps: where the white is part, on water that runs.)
        // (On level water only: a pool's trail lies on the level stretches below its fall; rapids, white by
        // their slope, 0.02 a metre or more, keep their round lumps and their one tap.)
        const float trail = saturate(rapids * 5.0) * saturate((0.9 - rapids) * 5.0) * saturate(speed / 0.5) *
                            saturate(1.0 - length(i.slope) / 0.02);
        // (On a river's own course the trail is its foam lines, below: no extra taps here.)
        const float stretch =
            1.0 + max((k_streak - 1.0) * saturate((speed - 2.0) / 6.0), coursed ? 0.0 : (k_trail_streak - 1.0) * trail);
        const float face_lean = length(i.slope);
        // (A river's own steps from less of a slope: a tall one drops at 0.3.)
        const float face = !weather ? 0.0 : coursed ? saturate((face_lean - 0.2) / 0.1) : saturate((face_lean - 0.35) / 0.3);
        if (face < 1.0) {
            // (On a river's own course, off its faces, the froth is the course's own, carried down it: course_foam.)
            if (coursed && weather) {
                course = course_foam(i.course.yx, course_speed, footprint, more);
                course_face = face;
                lumps = course.x;
                // (A pool's trail: the froth drawn out into the lace's lines.)
                lumps = lerp(lumps, saturate(0.5 + (course.z - k_line_at) * 2.5), trail);
            } else {
                lumps = streaked_lumps(crest, at, flow, stretch, footprint, weather);
            }
        }
        if (face > 0.0 && coursed) {
            const float3 face_n = normalize(float3(-i.slope.x, 1.0, -i.slope.y));
            const float face_footprint = distance * 2.0 / max(f.p11 * f.height, 1e-6) / max(abs(dot(v, face_n)), 0.05);
            drop = float3(drop_drawn(i.course.x, i.course.y, face_footprint), face);
            course_face = face;
            // (What foam the bank and the rocks add there keeps to the same threads.)
            lumps = lerp(lumps, drop.x, face);
        } else if (face > 0.0) {
            const float2 down = -i.slope / face_lean;
            const float fall = clamp(max(dot(flow, down), 0.0) * (1.0 + face_lean), k_face_fall_least, k_face_fall_most);
            const float2 face_flow = down * fall;
            const float3 face_n = normalize(float3(-i.slope.x, 1.0, -i.slope.y));
            const float face_footprint = distance * 2.0 / max(f.p11 * f.height, 1e-6) / max(abs(dot(v, face_n)), 0.05);
            const float u = frac((camera_place.y + p.y) / k_face_period);
            const float w = abs(2.0 * u - 1.0);
            const float l0 = streaked_lumps(crest, at - down * (u * k_face_period), face_flow, k_streak, face_footprint, weather);
            const float l1 = streaked_lumps(crest, at - down * (frac(u + 0.5) * k_face_period) + float2(5.1, 1.7),
                                            face_flow, k_streak, face_footprint, weather);
            // (Two unlike patterns halfway averaged are calmer: scaled back to one's spread.)
            const float face_lumps = saturate(0.5 + (lerp(l0, l1, w) - 0.5) * rsqrt(max((1.0 - w) * (1.0 - w) + w * w, 0.5)));
            lumps = lerp(lumps, face_lumps, face);
        }
    }
    // The shore's foam: soft, thinning out over the shallows as it deepens
    // and broken into lumps (carried down a river), never a solid band: its
    // inner edge followed the depth's contour, which on a bank steeper than
    // the ground's triangles are wide zig-zags with them, in white teeth.
    float shore_foam = look.waves > 0.0 && !sheet // (the rock behind a fall's sheet is no shore of it)
                                 ? saturate(shore * 1.25 - 0.45 + (lumps - 0.5) * 1.2) * shore * saturate(look.waves)
                                 : 0.0;
    // (Still water laps at a wall, a pier or a crate without a shore's foam: down its side the depth runs through
    // all of the foam's in a hand's width, a pale stripe round whatever stands in a lake, PC water_place14.)
    // (What moves, a river's or a flood's, churns against it.)
    const float shelves = !coursed && push.sea_on == 0u ? lerp(smoothstep(0.25, 0.65, bed_up), 1.0, saturate(speed / 0.5)) : 1.0;
    shore_foam *= shelves;
    // (The froth's share sets how much: a fall is mostly white, broken by streaks of clear water running down
    // it, never one solid sheet; at 1.5 the lumps' spread saturated it everywhere in rapids.)
    const float white = drop.z > 0.0 ? drop.x * saturate(max(rapids * 1.4, (speed - 2.0) / 4.0)) * sheet_white :
                        rapids > 0.0 || speed > 2.0
                            ? saturate(rapids * 1.4 + saturate((speed - 2.0) / 6.0) * 0.6 - 0.7 + (lumps - 0.5) * 2.2 + stand_crest * 0.6) *
                                  saturate(rapids * 20.0 + (speed - 2.0)) * sheet_white
                            : 0.0;
    // On a river's own course the white lies in mats: where the froth's patches rise over what the speed, the
    // rapids and a standing wave's crest leave clear, broken up inside by the froth and its lace (never whole).
    // (A standing wave's crest by itself drew a ladder of white bars across a fast level river, PC
    // water_rivers3: it only draws the mats to it.)
    float white_all = white;
    float froth_share = 0.0;
    float froth_amount = 0.0; // the mats' share of the course's foam, to be drawn through its cells (below)
    if (course.x >= 0.0 && course_face < 1.0) {
        // (Never all of it: the whitest rapids keep dark water showing between their mats, as real ones do.)
        const float share = min(saturate(k_froth_share * saturate((speed - 2.0) / (k_froth_full - 2.0)) + rapids * 1.2 + stand_crest * 0.15), 0.92);
        const float mat = saturate((course.y + (course.x - 0.5) * 0.5 - (1.0 - share)) / 0.12);
        const float mats = mat * saturate(0.45 + (course.x - 0.5) * 2.2 + (course.z - 0.7)) * saturate(rapids * 20.0 + (speed - 2.0)) * sheet_white;
        white_all = lerp(mats, white, course_face);
        // (Through the cells: a soft amount, the mats' edges thinning over a metre to lace.)
        const float lump = 0.45 * course.x + 0.3 * more.octaves.x + 0.25 * more.octaves.y;
        froth_share = share * saturate(rapids * 20.0 + (speed - 2.0));
        froth_amount = share > 0.0 ? saturate((course.y + (lump - 0.5) * 1.3 - (1.0 - share)) / 0.4 + 0.05) * saturate(rapids * 20.0 + (speed - 2.0)) : 0.0;
    }
    // Surf: where it shoals, waves run in to the shore in bands (their
    // crests along the depth's contours, coming in as the depth they are
    // at falls), breaking into foam as it gets shallow, broken up by the crests.
    float surf_foam = 0.0;
    // (Where the bed shelves: over a level one, a pool's, nothing runs in.)
    // (Far steeper is an edge: a body's side, a rock's, not a beach.)
    // (Not on running water: a river carries its waves down it, none run in to its banks; the
    // bands lit every break in its bed, the foot of each bank and a crater's sides, every wave.)
    const float shelving = saturate(bed_slope / k_surf_shelving) * saturate(2.0 - bed_slope / k_surf_edge) *
                           saturate(1.0 - speed / k_surf_still);
    // (Only where the wind has room to raise waves that break: a narrow lake,
    // a pond, has none; its depth's contours drew lines down its bed.)
    if (look.waves > 0.0 && look.surf > 0.0 && bed_depth < k_surf_depth && shelving > 0.0) {
        const float theta = 6.2831853 * (bed_depth / k_surf_spacing + push.surf_clock / k_surf_period);
        const float band = pow(saturate(0.5 + 0.5 * sin(theta)), 6.0);
        const float breaking = saturate(1.2 - bed_depth / k_break_depth);
        surf_foam = saturate(band * breaking * push.surf * look.surf * saturate(look.waves) * (0.6 + crest)) * shelving * shelves;
    }
    // Where the sea's corners carry the breakers the foam is theirs: none on a wave's glassy face before
    // it breaks; a white cap along the crest as its lip starts out; then the bore, white from its foot up
    // over its crest, trailing foam that thins out behind it; and what the last waves left lying between
    // the lines in the shallows. All broken up by the froth's lumps.
    if (push.sea_on != 0u && i.lip.x > 0.0) {
        const float size = breaker_size(look.waves, look.surf);
        const float break_depth = max(k_break_depth * size, 1e-3);
        float a = i.breaker.z - floor(i.breaker.z);
        if (a > 0.5) {
            a -= 1.0;
        }
        const float x = i.breaker.w - a * k_surf_spacing / break_depth;
        // (The river's froth, standing: bent wisps and lace, not the soft blobs plain noise gave, PC water_ocean1.)
        // (One pattern that stays as it lies, lying_foam: half course_foam's noise, and it does not re-form.)
        const float2 surf_at = float2(at.x - k_course_period * floor(at.x / k_course_period), at.y);
        float froth = 0.5;
        if ((fields.on & 4u) != 0u) {
            // (Through the same cells as the chop's foam: lace where the white thins, bubbles where it is thick.)
            const float2 cells = foam_cells(fields, camera_place.xz + p.xz, footprint);
            froth = (0.25 + 0.75 * cells.x) * cells.y;
        } else {
            const float3 wisps = lying_foam(surf_at, footprint);
            froth = saturate(wisps.x + (wisps.y - 0.6) * 0.5);
        }
        const float patch_seen = saturate(2.0 - footprint / k_froth_patch.y);
        const float patch = patch_seen > 0.0 ? lerp(0.5, saturate(0.5 + (course_noise(surf_at, k_froth_patch, 91u) - 0.5) * 1.2), patch_seen) : 0.5;
        float white = 0.0;
        if (lip_drawn) {
            // The lip: glassy where it leaves the crest, torn white toward its edge.
            // (And where it joins the crest, the crest's cap.)
            // (White from a tenth along it, it was a grey band rolled over the wave: PC water_ocean3.)
            // (With the mesh fine near the eye the lip is a smooth curl, PC water_ocean6: glass from its root
            // to past its top, white from there, sooner the further it has been thrown.)
            white = max(smoothstep(0.4 - 0.2 * i.lip.z, 0.75 - 0.2 * i.lip.z, i.lip.y + (froth - 0.5) * 0.6),
                        0.7 * (1.0 - smoothstep(0.0, 0.06, i.lip.y)));
        } else if (x > 0.0 && x < 1.2) {
            const float broken = 1.0 - smoothstep(k_lip_to, 1.0, x);
            const float starting = 1.0 - smoothstep(1.0, 1.2, x);
            const float cap = starting * smoothstep(-0.03, 0.0, a) * (1.0 - smoothstep(0.03, 0.08 + 0.3 * broken, a));
            const float front = broken * smoothstep(-0.2, -0.08, a) * (1.0 - smoothstep(0.0, 0.05, a));
            const float trail = broken * exp(-max(a, 0.0) / 0.1) * step(0.0, a);
            white = max(cap, max(front, trail * 0.9));
        }
        const float lying = lip_drawn ? 0.0 : saturate(1.0 - i.breaker.w / 0.6) * smoothstep(0.55, 0.8, patch) * 0.5;
        const float theirs = saturate(max(white, lying) * 1.7 - 0.55 + (froth - 0.5) * 1.8) * saturate(look.waves) * look.surf;
        surf_foam = lerp(surf_foam, theirs, saturate(i.lip.x * 3.0)) * (lip_drawn ? 1.0 : saturate(1.0 - i.lip.y / i.lip.x));
    }
    if (giant_white > 0.01) {
        float froth;
        if ((fields.on & 4u) != 0u) {
            // (Twice, the second as large as a house: a wall of white water is lumps of it.)
            const float2 place = camera_place.xz + p.xz;
            const float2 cells = foam_cells(fields, place, footprint);
            froth = (0.25 + 0.75 * cells.x) * cells.y;
        } else {
            const float3 wisps = lying_foam(float2(at.x - k_course_period * floor(at.x / k_course_period), at.y), footprint);
            froth = saturate(wisps.x + (wisps.y - 0.6) * 0.5);
        }
        const float lumps = 0.5 + (weather_noise(camera_place.xz + p.xz, 4.0, 95u) - 0.5) * 0.6 * saturate(2.0 / footprint - 1.0) +
                            (weather_noise(camera_place.xz + p.xz, 1.0, 96u) - 0.5) * 0.4 * saturate(0.5 / footprint - 1.0);
        const float whole = saturate(giant_white * 1.9 - 0.35 + (lumps - 0.5) * 0.7 + (froth - 0.5) * 0.5);
        const float lace = saturate(giant_white * 1.5 - 0.6 + (froth - 0.5) * 2.0 + (lumps - 0.5) * 0.6);
        surf_foam = max(surf_foam, lerp(whole, lace, saturate(giant_laced)));
    }
    // (Under the chop the whitecaps are the foam its own waves lay, below: the made-up ones, soft patches by
    // the made-up waves' crests, lay over them as smooth grey ovals, PC water_ocean9.)
    // (None on a river: its waves are the current's, no wind has room to raise one that breaks; on it they lay as
    // rows of grey ovals, PC water_place9. On a lake the more the rougher it is made: a pond's ripples never break.)
    // (Its look says how many. What rides the sea's swell, a river's plume over it, has the sea's.)
    const float open_sea = push.sea_on != 0u || (i.look & k_swell_bit) != 0u ? 1.0 : look.caps;
    float caps = i.chop.z < 1.0 && open_sea > 0.0 && (parts_off & k_off_whitecaps) == 0u ? whitecap_foam(push.whitecaps, push.whitecap_z, crest, look.waves, footprint, at, weather, sky_on ? sky.wind : float2(0.0, 0.0),
                                                push.rain_clock) * (1.0 - saturate(i.chop.z)) * open_sea : 0.0;
    // Where the chop folded the surface over itself it broke: the foam it laid (thick and whole where it
    // has just broken, thinning to torn lace as it fades) lies on the water it was laid on, drawn through the
    // rivers' foam pattern there. More of it under some gusts than others (the fields repeat; the gusts do
    // not), and past where a pixel shows the pattern the sea carries the foam's share evenly.
    if (i.chop.z > 0.0 && (parts_off & k_off_whitecaps) == 0u) {
        const float2 lies = camera_place.xz + i.chop.xy;
        // (The fields' samples are three quarters of a metre apart, and foam read straight from them lay in
        // smooth grey ovals, PC water_ocean9: the place read is pushed about by a metre of noise so its edges
        // tear, and even the thickest foam is drawn through the lace, never as a whole sheet.)
        SamplerState wrap = get_sampler(k_sampler_linear_wrap);
        // (First whether any foam lies near at all, read where it is two levels coarser: most of the sea has
        // none, and the rest is not worked out there.)
        float near_foam = 0.0;
        [unroll]
        for (uint g = 0u; g < 2u; ++g) {
            const float level = clamp(log2(max(footprint, 1e-4) * k_chop_samples / fields.tile[g]), 0.0, 7.0);
            Texture2D<float4> move = read_texture(fields.move[g]);
            near_foam = max(near_foam, move.SampleLevel(wrap, chop_uv(fields, g, i.chop.xy), min(level + 2.0, 7.0)).w);
        }
        float lying = 0.0;
        if (near_foam > 0.002) {
            // (The push fades as a pixel outgrows it: there it only made noise.)
            const float2 torn_at = i.chop.xy +
                (float2(weather_noise(lies, 1.7, 85u), weather_noise(lies, 1.7, 87u)) - 0.5) * (2.4 * saturate(2.0 - footprint / 0.85)) +
                (float2(weather_noise(lies, 0.45, 81u), weather_noise(lies, 0.45, 83u)) - 0.5) * (0.7 * saturate(2.0 - footprint / 0.22));
            [unroll]
            for (uint k = 0u; k < 2u; ++k) {
                const float level = clamp(log2(max(footprint, 1e-4) * k_chop_samples / fields.tile[k]), 0.0, 7.0);
                Texture2D<float4> move = read_texture(fields.move[k]);
                lying = max(lying, move.SampleLevel(wrap, chop_uv(fields, k, torn_at), level).w);
            }
        }
        const float lain = lying > 0.0 ? saturate(lying * i.chop.z * (0.4 + 1.2 * weather_noise(lies, 160.0, 89u))) : 0.0;
        // (From thirty metres off a pixel has outgrown the lace, and the foam lay as smooth white blobs with
        // soft edges, PC water_ocean11: before the lace it is broken into patches and streaks a metre or
        // three across, which a pixel shows from much further; thick foam keeps its core, thin foam its scraps.)
        float broken = lain;
        if (lain > 0.03 && footprint < 4.0) {
            // (Cells that go into the place's wrap a whole number of times: no jump where it wraps.)
            const float2 patch_seen = saturate(2.0 - footprint / float2(2.0, 0.5));
            const float small = patch_seen.y > 0.0 ? lerp(0.5, weather_noise(lies + float2(7.0, 3.0), 1.0, 93u), patch_seen.y) : 0.5;
            const float gaps = lerp(0.5, weather_noise(lies, 4.0, 91u), patch_seen.x) * 0.6 + small * 0.4;
            // (Thinned and thickened by them, never cut: taking them from the foam's amount left none of the thin
            // foam that lingers behind a crest, a third of a gale's sea, and with it none of the lace.)
            broken = lerp(lain, saturate(lain * (1.45 - 0.9 * gaps)), patch_seen.x);
        }
        float white = broken;
        if ((fields.on & 4u) != 0u) {
            // Drawn through a froth's cells (the foam's pattern, read at two sizes, the larger turned): thick
            // foam is whole but for its bubbles' shading, and as it thins only the lace along the cells' walls
            // is left, the coarse lace last. Far off the pattern's smaller levels are its mean: an even share.
            if (broken > 0.02) {
                const float2 cells = foam_cells(fields, lies, footprint);
                const float lace = cells.x;
                // (The foam's amount rises over a metre at a patch's edge (the fields' samples): steep gains on it
                // drew every patch as a flat white shape with a crisp edge and a few strands, PC water_ocean16.
                // Over the thin half of that rise only the lace shows, then the cells fill in.)
                const float web = lace * smoothstep(0.02, 0.3, broken);
                const float fill = smoothstep(0.35, 0.9, broken);
                white = max(web, fill) * cells.y;
                white *= sqrt(white); // (foam in the sun is far brighter than the water: a fifth of it shows as white)
            } else {
                white = 0.0;
            }
        }
        // (With no pattern yet, its first frames: the foam as it lies.)
        caps = max(caps, white);
    }
    // Round what stands in it: broken up by lumps of froth carried off with the flow.
    float parted_foam = 0.0;
    if (obstacle_foam > 0.02 && frozen < 1.0) {
        if (coursed && weather && (parts_off & k_off_froth) == 0u && course.x < 0.0 && drop.z <= 0.0) {
            course = course_foam(i.course.yx, course_speed, footprint, more);
            course_face = 0.0;
        }
        // (The white water's lumps where it has them: the same.)
        const float broken = lumpy ? lumps : course.x >= 0.0 ? course.x : white_lumps(crest, at, flow, footprint, weather);
        parted_foam = saturate(obstacle_foam * 1.5 - 0.45 + (broken - 0.5) * 1.2) * saturate(obstacle_foam * 4.0);
    }
    // What is driven through the water churns it white: the thicker, the more of the foam's lace is there, so it
    // comes apart into strands at its rim and as it thins (dimmed all alike it was a disc with an edge). Too far
    // off to tell the strands, their mean.
    if (wake_foam > 0.02 && (parts_off & k_off_whitecaps) == 0u) {
        const float2 cells = (fields.on & 4u) != 0u ? foam_cells(fields, camera_place.xz + p.xz, footprint) : float2(0.5, 1.0);
        const float strands = 0.85 * smoothstep(0.0, 1.0, (cells.x - (1.0 - 1.15 * wake_foam)) / 0.35);
        const float mean = 0.6 * smoothstep(0.1, 0.9, wake_foam);
        caps = max(caps, lerp(strands, mean, smoothstep(0.02, 0.12, footprint)) * cells.y);
    }
    const float parted_all = parted_foam; // (glowing plankton's)
    // On a river's own course all of that is one foam, drawn through its froth's cells.
    float foam_shade = drop.z > 0.0 ? drop.y : 1.0;
    if (course.x >= 0.0 && (fields.on & 4u) != 0u && course_face < 1.0) {
        const float amount = max(froth_amount, max(shore_foam * edge, parted_foam));
        float2 drawn = float2(0.0, 1.0);
        if (amount > 0.03) {
            drawn = froth_drawn(amount, froth_cells(fields, more, footprint), more.octaves);
        }
        // (Past where a pixel shows the patches their mean white, which the even amount there is not: thin
        // foam vanished and thick foam went solid.)
        drawn = lerp(drawn, float2(k_froth_far * froth_share * sqrt(froth_share), 0.9), saturate(footprint / k_froth_patch.y - 1.0));
        // (The banks' and the rocks' foam is no part of that mean: as much of it as there is.)
        drawn.x = max(drawn.x, 0.7 * max(shore_foam * edge, parted_foam) * saturate(footprint / k_froth_patch.y - 1.0));
        white_all = lerp(drawn.x * sheet_white, white, course_face);
        shore_foam *= course_face;
        parted_foam *= course_face;
        foam_shade = lerp(drawn.y, drop.y, course_face);
    }
    // Foam lines: on any river that runs, a few thin lines of foam carried down its course (none on slow
    // water; in rapids they run on into the white until that covers them: ended where a rapid began, they stopped at
    // a line across the river, PC water_place12). Past where a pixel is as wide as a line they are told from the
    // water no more: there the river carries their share evenly (and no more is read for them).
    float line_foam = 0.0;
    if (coursed && weather && rapids < k_line_rapids && speed > k_line_from) {
        const float running = saturate((speed - k_line_from) / (k_line_full - k_line_from));
        const float seen = saturate(2.0 - footprint / k_line_width);
        float drawn = 0.0;
        if (seen > 0.0) {
            if (course.x < 0.0) {
                course = course_foam(i.course.yx, course_speed, footprint, more);
            }
            const float patch = saturate((course.y - 0.38) * 3.0);
            const float torn = 0.25 + 0.75 * smoothstep(0.35, 0.62, 0.5 * (more.octaves.x + more.octaves.y));
            const float strand = patch > 0.0 ? lerp(foam_strand(more.lies.xy, footprint), foam_strand(more.lies.zw, footprint), more.second) : 0.0;
            [branch] if (strand > 0.0) {
                const float bubbles = (fields.on & 4u) != 0u ? froth_cells(fields, more, footprint).x : 0.5;
                drawn = 0.75 * strand * patch * torn * (0.35 + 0.7 * bubbles);
            }
        }
        line_foam = lerp(k_line_share, drawn, seen) * running * saturate(1.0 - rapids / k_line_rapids);
    }
    const float foam = max(max(max(max(max(shore_foam, surf_foam), caps) * edge, white_all * run_out), parted_foam), line_foam) * (1.0 - frozen) * (1.0 - slush);
    // (Falls and their plunge pools only, where the rapids are whole, and a face whose own surface leans past
    // 0.2, wholly by 0.5: rapids are whole by a tenth's slope, and over a third of them milked every sloping
    // river; and never the swell's lean or the water parted round a rock, which milked a rough sea.)
    // (A fall's lip is glassy: the water goes over whole and clear, and whitens as it breaks up.)
    // (Down a river's step the clear tongues between the white stay dark.)
    const float aerated = saturate(max((rapids - 0.9) * 10.0, (length(i.slope) - 0.2) / 0.3)) * (1.0 - frozen) * sheet_white * run_out *
                          lerp(1.0, 0.7 * drop.x, drop.z);
    // The screen's ray and the voxel cone, unless foam hides the mirror
    // (water reflects at least a fiftieth even seen straight down: no cut-off by angle).
    // (But the traced part of it, what stands over the sky in the mirror, only where the mirror is a
    // fortieth of the pixel and more, wholly by a twentieth: seen from steeply above, through foam or at
    // the water's thin edge, a hill's reflection in place of the sky's is a few hundredths of the pixel,
    // and its cone a third of the water pass, PC water_cost1. Ice mirrors by its own share.)
    // (The mirrored view's image is no part of it: that is there to its full share at any angle.)
    // (Not what lies snowed over: that mirrors nothing. A sea's ice by its own mirror's share, and the water
    // between its floes by the water's, whichever is the more: they share the one reflection.)
    const float iced_bare = frozen > 0.0 ? 1.0 - snowed / frozen : 1.0;
    const float iced_mirror = sea_iced ? smoothstep(k_traced_from, 2.0 * k_traced_from, iced_bare * frozen * (k_ice_f0 + (1.0 - k_ice_f0) * pow(1.0 - n_dot_v, 5.0)))
                                       : saturate(8.0 * iced_bare);
    const float water_mirror = fresnel * edge * (1.0 - foam);
    const float traced_share = sea_iced ? max(smoothstep(k_traced_from, 2.0 * k_traced_from, water_mirror * (1.0 - frozen) * (1.0 - 0.8 * slush)), iced_mirror)
                                        : lerp(smoothstep(k_traced_from, 2.0 * k_traced_from, water_mirror), iced_mirror, frozen);
    const bool mirror_shows = foam < 0.95;
    const bool traced_shows = mirror_shows && traced_share > 0.0;
    // The mirror: the sky along it (its air and the northern lights in it; the
    // sun's disc is the glint), or the flat hemisphere without the sky; a cone through the
    // lit voxel world in front of that where the screen will not show it.
    const float3 r = reflect(v, n);
    const float3 r_up = normalize(float3(r.x, max(r.y, 0.01), r.z));
    float3 mirrored = sky_on && (parts_off & k_off_sky) == 0u ? clouded_sky(sky, sample_sky(sky, r_up) + aurora_mirrored(sky, r_up), sky_up) : ambient_light(f, r_up);
    // The world mirrored in its still surface (planar reflections, src/mirror.h:
    // this water is the frame's reflector): what the mirrored view drew along
    // the mirror direction, sharp, behind the camera and off screen too. A
    // point down the mirror direction, mirrored in the plane, is where the
    // frame's camera would see its reflection in still water; the image holds
    // it there, flipped left to right. Where that view drew nothing (its sky,
    // or past its distance: its depth says) the rest below stands; the four
    // texels round the place are weighed by hand, those drawn alone, so no
    // sky or background bleeds in at a thing's outline.
    // (What the water pass sees of the water, for the choice of the frame's
    // reflector: one pixel in k_seen_step squared counted, the seas' apart.)
    // (A fall's sheet is none of a reflector's.)
    if (have && (e.water_seen_on & 1u) != 0u && !sheet && (pixel.x % k_seen_step) == 0 && (pixel.y % k_seen_step) == 0) {
        uint was;
        write_buffer(e.water_seen).InterlockedAdd(push.sea_on != 0u ? 0 : 4, 1u, was);
    }
    float planar = 0.0;
    float3 planar_light = float3(0.0, 0.0, 0.0);
    // How far along the mirror direction the mirrored view saw nothing (it drew the world out to
    // planar_far from the mirrored eye, which the ray from here runs on from): the voxel cone
    // need only look past it. (The costliest part of the cone is its first metres, a voxel or
    // less a step; on a lake mirroring the sky that was most of the water pass.)
    float empty_to = 0.0;
    // How much the mirrored view stands for this pixel's reflections (1: all its reach round it).
    float mirror_here = 0.0;
    if (mirror_shows && have && e.planar_on == 2u) {
        const float off = dot(e.planar_plane.xyz, p) + e.planar_plane.w;
        const float3 q = p - e.planar_center;
        const float on_plane = saturate(2.0 - abs(off) / max(e.planar_reach, 1e-3));
        // (Nothing further from the mirrored eye than the view drew can be in it.)
        const float3 mirrored_eye = e.planar_plane.xyz * (-2.0 * e.planar_plane.w);
        const bool in_reach = e.planar_far <= 0.0 || length(p - mirrored_eye) < e.planar_far;
        const float box = max(abs(dot(q, e.planar_across)), abs(dot(q, e.planar_up)));
        if (in_reach && box <= 1.0) {
            // (Fading out over the image's last tenth, as the image itself does, and over the reach's. A sea's
            // to 16 m off its plane, not the image's 2: a gale's crests and troughs are as much that sea.)
            const float of_plane = push.sea_on != 0u ? saturate(2.0 - abs(off) / k_mirror_swell) : on_plane;
            mirror_here = e.planar_fade * of_plane * saturate((1.0 - box) * 10.0) *
                          (e.planar_far > 0.0 ? saturate(10.0 * (1.0 - length(p - mirrored_eye) / e.planar_far)) : 1.0);
        }
        if (on_plane > 0.0 && in_reach && box <= 1.0) {
            // How far the still mirror's ray runs from here to what the view drew there (its depth at this
            // point, which every point along that ray lies over): a wave's lean moves the image by that
            // distance times its angle. At a fixed 20 m a bank a few metres off swung about in blobs as
            // wide as itself, and far hills hardly moved (PC 12-17: the shore "stylized"). The sky: far.
            float ray = k_planar_ray_sky;
            {
                Texture2D<float> image_depth = read_texture_float(e.planar_depth);
                uint image_w, image_h;
                image_depth.GetDimensions(image_w, image_h);
                // (The mirrored view sees a point where the frame sees its mirror image.)
                const float4 here_clip = to_clip(f, p - e.planar_plane.xyz * (2.0 * off));
                if (here_clip.w > 1e-4) {
                    const float2 here_uv = clamp(float2(0.5 - 0.5 * here_clip.x / here_clip.w, 0.5 - 0.5 * here_clip.y / here_clip.w),
                                                 e.planar_box.xy, e.planar_box.zw);
                    // (The four texels round it weighed: one texel's alone stepped the length from texel to texel,
                    // and a wave's lean turned each step into a jump of the image: rings and stair steps on the
                    // water, PC shore1 12-18. A texel with nothing drawn (the sky's) counts as the sky's length.)
                    const float2 at_texel = here_uv * float2(image_w, image_h) - 0.5;
                    const int2 corner = int2(floor(at_texel));
                    const float2 part = at_texel - float2(corner);
                    // The mirrored view's depth (mirror.cpp): 1 - s * (in front of the plane, less a margin)
                    // / its view depth w. Along the ray from the mirrored eye through here both grow
                    // linearly from the eye, so the hit's w, then how much further it is than here.
                    const float s_depth = 0.95 * rsqrt(1.0 + 1.0 / (f.p00 * f.p00) + 1.0 / (f.p11 * f.p11));
                    const float c = e.planar_plane.w - k_mirror_margin; // (the camera's height over it)
                    const float here_below = (c + off - k_mirror_margin) / here_clip.w;
                    const float to_here = length(p - mirrored_eye);
                    // (Weighed as how near, 1 / (to_here + ray): a quarter of the sky's 400 m averaged as a length
                    // threw a thing's outline a hundred metres off.)
                    float nearness = 0.0;
                    for (int tap = 0; tap < 4; ++tap) {
                        const int2 step = int2(tap & 1, tap >> 1);
                        const int2 texel = clamp(corner + step, int2(floor(e.planar_box.xy * float2(image_w, image_h))),
                                                 int2(floor(e.planar_box.zw * float2(image_w, image_h))));
                        const float weight = (step.x != 0 ? part.x : 1.0 - part.x) * (step.y != 0 ? part.y : 1.0 - part.y);
                        const float d = image_depth.Load(int3(texel, 0));
                        float one = k_planar_ray_sky;
                        if (d > 0.0) {
                            const float below = here_below - (1.0 - d) / s_depth;
                            if (below > 1e-6) {
                                one = clamp(to_here * (c / below / here_clip.w - 1.0), k_planar_ray_least, k_planar_ray_sky);
                            }
                        }
                        nearness += weight / (to_here + one);
                    }
                    ray = clamp(1.0 / max(nearness, 1e-9) - to_here, k_planar_ray_least, k_planar_ray_sky);
                }
            }
            // The mirrored view along the waves' mirror direction, smeared by the ripples too small to draw:
            // seven looks, five spread up and down the way the surface's tilt throws the image (twice the
            // tilt: a reflection on rough water is a streak toward the eye) and two to the sides, by how much
            // the surface leans here. (One sharp look, moved about by the swell's lean, drew the trees over
            // the sea as swirls of camouflage, PC water_ocean2 to 7; the owner: "still doesn't look
            // realistic". Still water leans nowhere: its mirror stays sharp.)
            {
                const float tilt = length(n.xz) / max(n.y, 0.2) + wind_sea.rough;
                const float rough = min(k_streak_still + k_streak_lean * tilt, k_streak_most);
                const float3 side = normalize(float3(-v.z, 0.0, v.x) + float3(1e-6, 0.0, 0.0));
                Texture2D<float4> image = read_texture(e.planar);
                Texture2D<float> image_depth = read_texture_float(e.planar_depth);
                uint image_w, image_h;
                image.GetDimensions(image_w, image_h);
                const float2 size = float2(image_w, image_h);
                const int2 first = int2(floor(e.planar_box.xy * size));
                const int2 last = int2(floor(e.planar_box.zw * size));
                float3 sum = float3(0.0, 0.0, 0.0);
                float drawn = 0.0;
                float weighed = 0.0;
                for (int look_at = 0; look_at < 7; ++look_at) {
                    // (Up and down: -1.5, -0.75, 0, 0.75, 1.5 of it; to the sides 0.6.)
                    const float up_by = look_at < 5 ? (float(look_at) - 2.0) * 0.75 : 0.0;
                    const float side_by = look_at < 5 ? 0.0 : (look_at == 5 ? -0.6 : 0.6);
                    const float share = look_at < 5 ? exp(-0.5 * up_by * up_by) : 0.6;
                    float3 way = r_up + float3(0.0, 2.0 * rough * up_by, 0.0) + side * (2.0 * rough * side_by);
                    way = normalize(float3(way.x, max(way.y, 0.01), way.z));
                    const float3 along = p + way * ray;
                    const float3 under = along - e.planar_plane.xyz * (2.0 * (dot(e.planar_plane.xyz, along) + e.planar_plane.w));
                    const float4 clip = to_clip(f, under);
                    if (!(clip.w > 1e-4)) {
                        continue;
                    }
                    const float2 uv = clamp(float2(0.5 - 0.5 * clip.x / clip.w, 0.5 - 0.5 * clip.y / clip.w), e.planar_box.xy, e.planar_box.zw);
                    // (Texel middles; the box holds the uv half a texel inside what was drawn. The middle look
                    // weighs the four texels round it, so a still mirror is as sharp as before; the others
                    // take the nearest.)
                    const float2 at_texel = uv * size - 0.5;
                    const int2 corner = int2(floor(at_texel));
                    const float2 part = at_texel - float2(corner);
                    weighed += share;
                    if (look_at == 2) {
                        for (int tap = 0; tap < 4; ++tap) {
                            const int2 step = int2(tap & 1, tap >> 1);
                            const int2 texel = clamp(corner + step, first, last);
                            const float weight = (step.x != 0 ? part.x : 1.0 - part.x) * (step.y != 0 ? part.y : 1.0 - part.y);
                            const float covered = image_depth.Load(int3(texel, 0)) > 0.0 ? weight * share : 0.0;
                            [branch] if (covered > 0.0) {
                                sum += image.Load(int3(texel, 0)).rgb * covered;
                                drawn += covered;
                            }
                        }
                    } else {
                        const int2 texel = clamp(int2(floor(at_texel + 0.5)), first, last);
                        const float covered = image_depth.Load(int3(texel, 0)) > 0.0 ? share : 0.0;
                        [branch] if (covered > 0.0) {
                            sum += image.Load(int3(texel, 0)).rgb * covered;
                            drawn += covered;
                        }
                    }
                }
                if (drawn > 1e-4) {
                    // (Faded out over the image's last tenth: its box's edge was a hard line where the voxel
                    // cone's blocky light took over. Looks that saw nothing drawn leave their share to the sky.)
                    planar = e.planar_fade * on_plane * (drawn / max(weighed, 1e-4)) * saturate((1.0 - box) * 10.0);
                    planar_light = min(sum / drawn, float3(60000.0, 60000.0, 60000.0));
                }
            }
            // What the view saw along the still surface's mirror direction: that ray runs on
            // from the mirrored eye through this point, so where the view drew nothing in the
            // texels round it, nothing it could draw lies on the ray (out to planar_far from the
            // mirrored eye; whole things are culled by their bounds, so none is cut short). The
            // cone, along the waves' mirror direction, starts that far out only where the two
            // directions are within four degrees (the cone's own samples are about ten across),
            // fading to none by eight, and by how much the point is on the plane: no seam where
            // either changes. (Only where a cone is to be traced at all.)
            const bool cone_wanted = (e.reflect_on & 1u) != 0u && e.gi_on != 0u && ((e.reflect_on & 16u) != 0u || mirror_here < 1.0);
            const float3 r_flat = reflect(v, e.planar_plane.xyz);
            const float bend = saturate((dot(r_up, r_flat) - k_empty_bend_none) / (k_empty_bend_full - k_empty_bend_none));
            [branch] if (cone_wanted && r_flat.y > 0.0 && bend > 0.0 && e.planar_far > 0.0) {
                const float3 flat_along = p + r_flat * k_planar_ray;
                const float3 flat_under =
                    flat_along - e.planar_plane.xyz * (2.0 * (dot(e.planar_plane.xyz, flat_along) + e.planar_plane.w));
                const float4 flat_clip = to_clip(f, flat_under);
                if (flat_clip.w > 1e-4) {
                    const float2 flat_uv = float2(0.5 - 0.5 * flat_clip.x / flat_clip.w, 0.5 - 0.5 * flat_clip.y / flat_clip.w);
                    if (all(flat_uv >= e.planar_box.xy) && all(flat_uv <= e.planar_box.zw)) {
                        Texture2D<float> image_depth = read_texture_float(e.planar_depth);
                        uint image_w, image_h;
                        image_depth.GetDimensions(image_w, image_h);
                        const float2 size = float2(image_w, image_h);
                        const float2 at_texel = flat_uv * size - 0.5;
                        const int2 corner = int2(floor(at_texel));
                        const float2 part = at_texel - float2(corner);
                        const int2 first = int2(floor(e.planar_box.xy * size));
                        const int2 last = int2(floor(e.planar_box.zw * size));
                        // (The empty texels' bilinear share, squared: no seam a texel out from what
                        // the view drew, where the cone's wide samples gave a soft edge.)
                        float empty = 0.0;
                        for (int tap = 0; tap < 4; ++tap) {
                            const int2 step = int2(tap & 1, tap >> 1);
                            const int2 texel = clamp(corner + step, first, last);
                            const float weight = (step.x != 0 ? part.x : 1.0 - part.x) * (step.y != 0 ? part.y : 1.0 - part.y);
                            empty += image_depth.Load(int3(texel, 0)) > 0.0 ? 0.0 : weight;
                        }
                        empty_to = 0.9 * max(e.planar_far - length(p - mirrored_eye), 0.0) * bend * on_plane * empty * empty;
                    }
                }
            }
        }
    }
    int2 hit_px = int2(0, 0);
    float trust = 0.0;
    const bool on_screen = planar < 0.999 && traced_shows && have && (e.reflect_on & 2u) != 0u && screen_ray(f, depth, p + float3(0.0, 2.0 * footprint * max(-v.y, 0.05), 0.0), r_up, hit_px, trust)
                           && trust > 0.0 && light.Load(int3(hit_px, 0)).a > 0.0;
    if (!on_screen) {
        trust = 0.0;
    }
    // (The cone by what of the pixel is left for it: the mirror's share less the mirrored view's image and
    // what the screen's ray found. Where those two show nearly all, it was traced in full for a hundredth.)
    // (Ice mirrors by its own share: all of it there.)
    // (Not where the water has the mirrored view, unless asked for, RenderSettings::planar_water_cone:
    // what that view leaves out shows the sky. Its coarse light lay on a choppy sea as murky patches,
    // and was the costliest part of the pass. By that view's share of the pixel, out of what its image left:
    // where the image fades out over something drawn the cone takes all it leaves, not the sky.)
    const float cone_for = (e.reflect_on & 16u) != 0u ? 1.0 : saturate((1.0 - mirror_here) / max(1.0 - planar, 1e-3));
    const float cone_left = fresnel * edge * (1.0 - foam) * (1.0 - planar) * (1.0 - trust);
    const float cone_share = planar < 0.999 && trust < 0.99
                                 ? min(traced_share, (sea_iced ? max(smoothstep(k_traced_from, 2.0 * k_traced_from, cone_left * (1.0 - frozen)), iced_mirror)
                                                             : lerp(smoothstep(k_traced_from, 2.0 * k_traced_from, cone_left), iced_mirror, frozen)) * cone_for)
                                 : 0.0;
    [branch] if (cone_share > 0.0 && traced_shows && have && (e.reflect_on & 1u) != 0u && e.gi_on != 0u) {
        VoxelWorld w;
        w.pool = e.voxel_pool;
        w.table = e.voxel_table;
        w.levels = e.voxel_levels;
        w.levels_offset = e.voxel_levels_offset;
        w.level_count = e.voxel_level_count;
        w.bricks_per_axis = e.voxel_bricks_per_axis;
        w.stand_ins = k_no_water | fallen_leaves(f.bare.x); // everything reflects but the water's own voxels (a river's upstream)
        w.lamps = e.gi_lamps;
        w.lamps_on = e.gi_lamps_on;
        const float4 cone = trace_reflection(w, write_buffer(e.gi_light), f, p, float3(0.0, 1.0, 0.0), r_up, k_water_cone,
                                             empty_to);
        mirrored = lerp(mirrored, cone.rgb + (1.0 - cone.a) * mirrored, cone_share);
    }
    // The mirrored view's image over both: planar of it, the rest the sky's
    // or the cone's with the screen's over them (added below, against the
    // mirror it was traced over).
    const float3 traced = mirrored;
    trust *= traced_share;
    mirrored = lerp(mirrored, planar_light, planar);
    trust *= 1.0 - planar;
    // The sun's glint off the waves (GGX), and the lamps'.
    // (Rain too far to make out roughens it.)
    const float alpha = 0.02 + 0.03 * saturate(look.waves) + 0.08 * rough + 0.06 * rain_here * (1.0 - rain_fine * saturate(1.0 - speed / 0.5)); // the glint's spread
    const float3 glint = f.sun_light.rgb * (water_highlight(n, -v, l, n_dot_v, alpha) * fresnel * sun);
    const float3 lamps = have && (parts_off & k_off_lamps) == 0u ? lamp_highlights(e, f, i.position.xy, p, own_view_z, n, -v, n_dot_v, alpha) : float3(0.0, 0.0, 0.0);
    float3 foam_light = float3(0.0, 0.0, 0.0);
    if (foam > 0.0 || aerated > 0.0) {
        // (A lip is a thin sheet of spray: the sun lights its white from either side.)
        const float sunned = lip_drawn ? 0.4 + 0.6 * abs(dot(n, l)) : saturate(dot(n, l));
        foam_light = k_foam_albedo * (sky_up + f.sun_light.rgb * (sunned * sun * 0.31830989));
        if (have) {
            foam_light += k_foam_albedo * lamp_diffuse(e, f, i.position.xy, p, own_view_z, n);
        }
        foam_light *= sheet_shade;
    }
    // The water's own light (all but what comes from under it).
    // (At the edge the surface fades into the bed seen through it: mirror, glint and lamps with it.)
    const float fresnel_e = fresnel * edge;
    // The sun through the waves' peaks: looking toward it, a face tilted to the eye is a thin wedge of water
    // the light comes through, coloured by the couple of metres of water it crossed (the glow along the
    // crests of a backlit sea).
    float3 through_peaks = float3(0.0, 0.0, 0.0);
    if (i.chop.z > 0.0 && sun > 0.0) {
        const float toward = pow(saturate(dot(v, l)), 3.0);
        // (Peaks, where the water is drawn together, not troughs; and what leans the pixel cannot show.)
        const float lean_to_eye = saturate(-(n.x * v.x + n.z * v.z) / max(n.y, 0.05) / k_peak_slope);
        const float facing = saturate(lean_to_eye * lean_to_eye + wind_sea.rough * wind_sea.rough / (k_peak_slope * k_peak_slope));
        const float peak = saturate(0.35 - 2.5 * wind_sea.pinch);
        through_peaks = f.sun_light.rgb * exp(-extinction * k_peak_water) *
                        (k_peak_glow * sun * toward * facing * peak * (1.0 - saturate(foam)));
    }
    const float3 body = lerp(deep + through_peaks, foam_light * k_aerated_light, aerated * k_aerated);
    // (The course's foam alone is shaded, and no darker than the aerated water between it.)
    foam_shade = lerp(1.0, max(foam_shade, 0.7 * aerated), saturate(white_all / max(foam, 1e-3)));
    float3 own = lerp(body * (1.0 - fresnel_e) + (mirrored * fresnel + glint + lamps) * edge, foam_light * foam_shade, foam);
    // Between a sea's floes: their feet under the water, green with what light comes through them, and grease
    // ice, dull and grey.
    float hidden = 0.0;
    if (sea_iced && (slush > 0.0 || foot > 0.0)) {
        float3 lit = sky_up + f.sun_light.rgb * (saturate(l.y) * sun * 0.31830989);
        if (have) {
            lit += lamp_diffuse(e, f, i.position.xy, p, own_view_z, n);
        }
        own += (k_floe_foot * lit - body) * (foot * (1.0 - fresnel_e) * (1.0 - foam));
        own = lerp(own, k_slush_albedo * lit, 0.8 * slush);
        hidden = max(0.8 * slush, foot);
    }
    // Leaves and twigs afloat: carried down a river's course at its own speed, turning slowly, gathered in loose
    // patches; on still water at rest, in wide drifts. White water swallows them; ice lies over them.
    // (Where a river's course lies on still water, a mouth's plume and what is drawn under it, there are none: the
    // look there is the still water's, which does not carry them.)
    float littered = 0.0;
    const float litter_away = min(footprint, pixel_width * 20.0);
    if (look.litter > 0.0 && weather && frozen < 1.0 && !sheet && !lip_drawn && pixel_width < 0.04) {
        const bool runs = coursed && course_speed > 0.05;
        float share = look.litter * k_litter_most;
        float swallowed = saturate(rapids * 5.0);
        float2 place = at;
        float2 ahead = float2(1.0, 0.0);
        if (runs) {
            place = float2(i.course.y - look.carried, i.course.x);
            share *= look.carried >= 0.0 && i.course.z - 1.0 < k_litter_wide ? 1.0 : 0.0;
            ahead = i.flow / course_speed;
        } else {
            share *= k_litter_still;
            swallowed = max(swallowed, saturate((speed - 0.1) / 0.1));
        }
        if (share > 0.0 && swallowed < 1.0) {
            const float2 seen_way = v.xz / max(length(v.xz), 1e-4);
            const float2 view = float2(dot(seen_way, ahead), dot(seen_way, float2(-ahead.y, ahead.x)));
            const float4 leaf = litter_here(place, runs ? k_course_period : k_weather_wrap, runs ? 0.0 : k_weather_wrap, share,
                                            runs ? float2(8.0, 4.0) : float2(32.0, 32.0), view,
                                            pixel_width, litter_away, runs ? 6.2831853 * 14.0 * look.carried / k_course_period : 0.0);
            littered = leaf.w * edge * (1.0 - frozen) * saturate(2.0 - pixel_width / 0.02) * (1.0 - 0.8 * saturate(foam)) * (1.0 - swallowed);
            if (littered > 0.0) {
                float3 lit = sky_up + f.sun_light.rgb * (saturate(l.y) * sun * 0.31830989);
                if (have) {
                    lit += lamp_diffuse(e, f, i.position.xy, p, own_view_z, float3(0.0, 1.0, 0.0));
                }
                own = lerp(own, leaf.rgb * lit, littered);
                hidden = max(hidden, littered);
            }
        }
    }
    // Lily pads over that, as far as the ground is known (faded out before it is not) and where the lake lies at its own
    // level: none on what it floods, live.
    const float lily_here = (1.0 - smoothstep(k_bed_reach * (2.0 / 3.0), k_bed_reach * 0.95, length(p.xz))) *
                            (1.0 - smoothstep(0.25, 0.4, abs(p.y - look.level)));
    if (look.lilies > 0.0 && lily_here > 0.0 && weather && frozen < 1.0 && !sheet && !lip_drawn && speed < 0.2 && !coursed) {
        const WaterBed bed = load_bed();
        if (bed.samples != 0u) {
            const float2 seen_way = v.xz / max(length(v.xz), 1e-4);
            const float4 pad = lilies_here(bed, at, p, look.lilies, seen_way, pixel_width, litter_away);
            const float pads = pad.w * edge * (1.0 - frozen) * saturate(2.0 - speed / 0.1) * lily_here * (1.0 - 0.7 * saturate(foam));
            if (pads > 0.0) {
                float3 lit = sky_up + f.sun_light.rgb * (saturate(l.y) * sun * 0.31830989);
                if (have) {
                    lit += lamp_diffuse(e, f, i.position.xy, p, own_view_z, float3(0.0, 1.0, 0.0));
                }
                // (Waxy: a dull sheen of the sky at a low angle.)
                own = lerp(own, pad.rgb * lit + sky_up * (0.5 * (0.04 + 0.5 * pow(1.0 - n_dot_v, 5.0))), pads);
                hidden = max(hidden, pads);
                littered = max(littered, pads);
            }
        }
    }
    // Glowing plankton: by night, where a wave breaks, something moves through it or a current runs round what stands
    // in it. (With no sky, by how little its sun gives.)
    if (look.plankton > 0.0 && frozen < 1.0) {
        const float dark = sky_on ? sky_night(sky) : 1.0 - saturate(2.0 * dot(f.sun_light.rgb, float3(0.2126, 0.7152, 0.0722)) * saturate(l.y));
        const float lights = max(stirred, max(caps, max(surf_foam, parted_all * saturate(speed / 0.3))) * edge);
        if (lights * dark > 0.001) {
            own += k_plankton_glow * (look.plankton * dark * plankton_lit(at, saturate(lights), footprint) * (1.0 - frozen) * (1.0 - littered));
        }
    }
    // Ice over it: lit as a rough surface (clear ice darker: the light goes
    // on into the water), a mirror where no snow lies, the sun's glint a
    // little spread; `hidden`: how much it hides what lies under it.
    float mirror_share = fresnel_e * (1.0 - 0.8 * slush) * (1.0 - littered); // how much of the mirror shows (the water's, the ice's where frozen)
    if (frozen > 0.0) {
        const float3 albedo = lerp(sea_iced ? k_floe_albedo : k_ice_albedo, k_ice_snow, snowed / max(frozen, 1e-4));
        // (The sky's light a little shut out by the hollow it lies in, and the light its
        // snowed banks give back of the sun in its place: in shadow the ground beside it
        // has that from the voxels' bounce, which the water pass does not trace (that cost
        // a quarter more). With the sky's alone, shaded snow on ice read bluer and darker
        // than shaded snow on its banks: PC ice1, 57/84/95 against 80/100/101 from 30 m at 16:00;
        // ice2 (0.72, 0.09) 65/82/90: still short, so more of both.)
        // (Under a cloud's shadow the banks lie in it too.)
        const float3 banks = k_ice_snow * f.sun_light.rgb *
                             (saturate(f.sun_direction.y) * ((sky.weather_flags & 2u) != 0u ? saturate(lying.y) : 0.0) * cloud_shadow(sky, p) * k_ice_banks * 0.31830989);
        float3 ice_light = albedo * (sky_up * k_ice_sky + banks + f.sun_light.rgb * (saturate(dot(n, l)) * sun * 0.31830989));
        if (have) {
            ice_light += albedo * lamp_diffuse(e, f, i.position.xy, p, own_view_z, n);
        }
        const float bare = 1.0 - snowed / max(frozen, 1e-4);
        const float ice_fresnel = (k_ice_f0 + (1.0 - k_ice_f0) * pow(1.0 - n_dot_v, 5.0)) * bare;
        const float3 ice_glint = f.sun_light.rgb * (water_highlight(n, -v, l, n_dot_v, 0.08) * ice_fresnel * sun);
        ice_light = ice_light * (1.0 - ice_fresnel) + mirrored * ice_fresnel + ice_glint;
        own = lerp(own, ice_light, frozen);
        mirror_share = lerp(mirror_share, ice_fresnel, frozen);
        hidden = lerp(hidden, sea_iced ? 1.0 : lerp(0.55, 1.0, snowed / max(frozen, 1e-4)), frozen);
    }
    // Sea smoke over what is open of it. (Hidden by it, the mirror and what lies under too.)
    const float smoke_over = sky_on && sky.sea_smoke > 0.0 && !sheet && !lip_drawn
                                 ? (sea_iced ? 1.0 - 0.8 * sea_ice_mean(sky.sea_ice) : 1.0 - frozen) : 0.0;
    if (smoke_over > 0.0) {
        const float smoke = sea_smoke(sky, at, v, distance, min(pixel_width / max(abs(v.y), 1e-3), 256.0)) * smoke_over;
        own = lerp(own, 0.9 * (sky_up + f.sun_light.rgb * (0.5 * sun * 0.31830989)), smoke);
        mirror_share *= 1.0 - smoke;
        hidden = lerp(hidden, 1.0, smoke);
    }
    // The air in front of it, as shading puts it over the scene; `through`:
    // how much of the water's own light comes through it.
    // `air`: the air's own light, the same over nothing (it is linear in
    // what is behind it).
    float through = 1.0;
    float3 color = own;
    float3 air = float3(0.0, 0.0, 0.0);
    // (Over both at once, whether what lies under the water shows or not, `air` being what is taken off that: the clouds and
    // the fog looked up twice over were half a millisecond and more of a screen of water, PC water_cost2, water_mouthcost1.)
    if (sky_on && (parts_off & k_off_air) == 0u) {
        under_sky_lit(sky, e, f, color, air, v, distance, uint2(pixel), through);
    }
    if (have && (parts_off & k_off_air) == 0u) {
        float unused = 1.0;
        color = apply_dust(e, f, color, v, distance, through);
        [branch] if (shows_through) {
            air = apply_dust(e, f, air, v, distance, unused);
        }
    }
    // What lies under it already holds the air in front of it (and the
    // little more to the bed): that air's light taken off, the rest dimmed
    // by the water.
    color += max(seen - air, float3(0.0, 0.0, 0.0)) * transmitted * ((1.0 - mirror_share) * (1.0 - foam) * (1.0 - aerated * k_aerated) * gather * (1.0 - hidden));
    // The screen's reflection over the mirror's (it holds its own air, as reflect.slang's).
    if (trust > 0.0) {
        color += (light.Load(int3(hit_px, 0)).rgb - traced) * (mirror_share * (1.0 - foam) * through * trust);
    }
    color = min(max(color, float3(0.0, 0.0, 0.0)), float3(60000.0, 60000.0, 60000.0));
    // (Between a fall's strands what was drawn behind it shows, the rock and the pool it lands on, and the sea
    // through a thinned out plume: blended over them by how much of the pixel it covers; all other water covers
    // its pixel whole.)
    if (lip_drawn) {
        // (A lip's edge is torn, and it comes out of the crest and breaks up as it lands.)
        const float torn = weather_noise(at, 0.5, 99u);
        // (Whole to its edge it was a bent sheet of plastic from close by, PC water_ocean4: from a third along
        // it thins to strands and drops of spray.)
        const float fine = weather_noise(at, 0.13, 101u);
        const float spray = i.lip.y + (torn - 0.5) * 0.6 + (fine - 0.5) * 0.5;
        veil *= saturate(i.lip.x * 2.0) * (1.0 - smoothstep(0.35, 0.95, spray)) * smoothstep(0.0, 0.1, i.lip.z) *
                (1.0 - smoothstep(0.85, 1.0, i.lip.z));
    }
    return float4(color, veil);
}

// Where the water drawn after the seas will cover its pixel whole (a river over the sea it runs into: over its bed,
// below the sea's level, the sea was all shaded for nothing, 2 to 3 ms of a 4K view down a river's mouth, PC
// water_mouthcost1): as near as can be in the depth the seas are tested against, and no colour. The same corners and
// the same first tests as ps_main.
struct WaterOver {
    float4 color : SV_Target;
    float depth : SV_Depth;
};
[shader("pixel")]
WaterOver ps_over(WaterVaryings i) {
    WaterOver o;
    o.color = float4(0.0, 0.0, 0.0, 0.0);
    // (Reverse-Z: nothing passes. By depth: what stands before that water does, and what lies on it does not.)
    o.depth = by_depth() ? i.position.z * (0.5 + 0.5 / k_by_depth) : 1.0;
    if (read_texture_float(push.depth).Load(int3(int2(i.position.xy), 0)) > (by_depth() ? i.position.z / k_by_depth : i.position.z) || i.shown < 0.9999 || i.fall.z > 0.0) {
        discard;
    }
    return o;
}

[shader("pixel")]
float4 ps_copy(float4 position : SV_Position) : SV_Target {
    const int2 pixel = int2(position.xy);
    float4 c = read_texture(push.light).Load(int3(pixel, 0));
    if (push.under_on == 0u) {
        return c;
    }
    const Frame f = load_frame(push.frame, push.frame_offset);
    const float3 ray = pixel_ray(f, position.xy);
    // (The surface over this pixel's near point: the swell's there.)
    const float level = under_level_at(ray.xz * f.near_plane);
    if (ray.y * f.near_plane >= level) {
        return c; // this pixel's near plane is above the surface
    }
    const float ray_length = length(ray);
    const float3 v = ray / ray_length;
    const float d = read_texture_float(push.depth).Load(int3(pixel, 0));
    float distance = d > 0.0 ? f.near_plane / d * ray_length : 1.0e6;
    // Not past where the view comes up through the surface (that the
    // surface's own pass draws over).
    if (v.y > 1e-5 && level > 0.0) {
        distance = min(distance, level / v.y);
    }
    const Look look = load_look(push.under_look);
    // Caustics on what is seen, where it is under the surface and the sun reaches it.
    const float3 l = f.sun_direction.xyz;
    if (d > 0.0 && look.waves > 0.0 && l.y > 0.0) {
        const float3 p = ray * (f.near_plane / d);
        const float bed_under = under_level_at(p.xz) - p.y;
        if (bed_under > 0.0) {
            const float footprint = length(p) * 2.0 / max(f.p11 * f.height, 1e-6) / max(abs(v.y), 0.05);
            float sun = 1.0;
            if (push.extras_on != 0u) {
                const Extras e = load_extras(push.extras, push.extras_offset);
                sun = sun_visibility(e.shadows, p, float3(0.0, 1.0, 0.0), l, footprint * shown_pixels(f));
                if (e.sky_on != 0u) {
                    sun *= cloud_shadow(load_sky(e.sky_params, e.sky_params_offset), p);
                }
            }
            if (sun > 0.0) {
                c.rgb *= lerp(1.0, caustic(p.xz, bed_under, footprint, look.waves, l), caustic_weight(f, sun));
            }
        }
    }
    c.rgb = min(under_camera_water(f, c.rgb, v, distance, ray), float3(60000.0, 60000.0, 60000.0));
    c.a = 1.0; // (the sky behind is water now: exposed as everything drawn is)
    return c;
}

// The waterline: half under, the water climbs the lens a little by its surface tension, and the band where it
// clings is itself a lens: what is seen through it is upside down and gathered, dark along its upper edge (the
// light there is bent away) with a thin bright line under it. It laps at the glass in low waves, never so far that
// the hard line where the surface itself is cut shows beside it (k_line_lap within its solid part). Over all the
// water, blended; drawn only where the near plane is part above the surface and part under it.
static const float k_line_broad = 0.013; // the band to each side, of the picture's height (renderer.cpp's k_water_line_broad)
static const float k_line_solid = 0.6;   // of it that hides all behind it
static const float k_line_lap = 0.5;     // of it that it laps up and down by
[shader("pixel")]
float4 ps_line(float4 position : SV_Position) : SV_Target {
    const Frame f = load_frame(push.frame, push.frame_offset);
    const float3 ray = pixel_ray(f, position.xy);
    const float over = ray.y * f.near_plane - under_level_at(ray.xz * f.near_plane); // metres over the surface, at the near plane
    const float2 rise = float2(ddx(over), ddy(over));
    const float steep = length(rise);
    if (push.under_on == 0u || !(steep > 1e-9)) {
        discard;
    }
    const WaterChop c = load_chop();
    const Look look = load_look(push.under_look);
    // (In pixels from the line, upwards over it.)
    const float broad = max(max(k_line_broad * c.line * f.height, 1.5 * saturate(c.line)), 1e-3);
    const float clock = push.surf_clock * (6.2831853 / k_surf_period);
    const float lap = 0.7 * sin(dot(ray.xz, float2(3.1, 2.3)) + 2.0 * clock) + 0.3 * sin(dot(ray.xz, float2(-6.7, 8.9)) + 5.0 * clock);
    const float from = over / steep;
    const float t = from / broad - k_line_lap * lap * saturate(look.waves);
    if (abs(t) >= 1.0) {
        discard;
    }
    // What it shows: from the other side of the line, five times as far off.
    const float2 q = clamp(position.xy - rise / steep * (6.0 * t * broad), float2(0.5, 0.5), float2(f.width, f.height) - 0.5);
    float4 seen = read_texture(push.light).Load(int3(int2(q), 0));
    const float3 sky = ambient_light(f, float3(0.0, 1.0, 0.0)) * 0.31830989;
    // (The sky behind everything is no light of the scene's here: its light from overhead in its place.)
    seen.rgb = lerp(sky, seen.rgb, saturate(seen.a));
    // (Below the line: through the water there, as ps_copy has it.)
    const float3 seen_ray = pixel_ray(f, q);
    const float seen_length = length(seen_ray);
    const float d = read_texture_float(push.depth).Load(int3(int2(q), 0));
    float seen_distance = d > 0.0 ? f.near_plane / d * seen_length : 1.0e6;
    if (seen_ray.y > 1e-5 && push.under_level > 0.0) {
        seen_distance = min(seen_distance, push.under_level * seen_length / seen_ray.y);
    }
    seen.rgb = under_camera_water(f, seen.rgb, seen_ray / seen_length, seen_distance, seen_ray);
    const float3 tint = exp(-water_extinction(look) * 0.8);
    float3 light = seen.rgb * tint * 0.7 + water_source(f, look, 1.0) * (1.0 - tint);
    light *= lerp(1.0, 0.35, smoothstep(0.0, 0.7, t)); // its upper edge
    // (The bright line, brighter and fainter along it: the water does not cling evenly.)
    const float bright = (t + 0.3) / 0.16;
    light += sky * ((0.38 + 0.2 * sin(dot(ray.xz, float2(9.7, -7.3)) + 3.0 * clock)) * exp(-bright * bright));
    const float shown = 1.0 - smoothstep(k_line_solid, 1.0, abs(t));
    return float4(min(light, float3(60000.0, 60000.0, 60000.0)), shown * min(c.line * 4.0, 1.0));
}
