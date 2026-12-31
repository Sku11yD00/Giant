// A mirror's view (planar reflections): the frame's camera mirrored in a
// reflector's plane sees, through the reflector, exactly what the reflector
// shows the frame's camera. The mirrored camera is an ordinary one (turned,
// not flipped: its image is the reflection flipped left to right, so
// triangles keep their winding and the frame's own pipelines draw it), with
// the frame's field of view: the pixel at (u, v) of the frame finds its
// reflection at (1 - u, v) of the mirror's image. One reflector a frame gets
// a view: the one facing the camera, in view and near enough that covers
// most of the screen (last frame's keeps it until another covers a quarter
// more, so two alike do not swap as the camera moves). Water's surfaces
// are reflectors too (Reflector::water: the water pass shows the image,
// not shading), with a distance of their own.
//
// Choosing (choose_reflector) is apart from the view (mirror_view): a frame
// with two eyes chooses once, by the head's view, and makes each eye its own
// view of the same reflector. (An eye's projection is off-centre: its view
// must then swap the left and right tangents for (1 - u, v) to hold;
// mirror_view takes the one symmetric projection the engine has today.)
//
// Positions stay relative to the frame's camera (the instances are), so the
// view carries where its eye is, and its depth is cut at the reflector's
// plane (nothing behind a mirror shows in it): clip z = w - s * d, d the
// metres in front of the plane, which falls along every ray of the view as
// depth must.
#pragma once

#include "giant/core/math.h"
#include "giant/core/types.h"
#include "giant/geometry/clusters.h"
#include "giant/render/renderer.h"

#include <span>
#include <vector>

namespace giant::render {

// Nothing nearer the plane than this is mirrored (metres): the reflector's
// own surface, and what lies on it, must not flicker in and out of its image.
inline constexpr float k_mirror_margin = 0.005f;
// Another reflector takes the view from last frame's only when it covers this many times as much.
inline constexpr float k_mirror_takeover = 1.25f;
// The share of the distance over which a reflector's image fades out.
inline constexpr float k_mirror_fade = 0.2f;

struct MirrorView {
    bool on = false;
    bool water = false; // the reflector is water's surface (Reflector::water)
    u32 reflector = 0;  // its index among the frame's
    View view;          // the mirrored camera
    Vec3 eye{};         // its place, relative to the frame's camera
    Vec3 normal{};      // the reflector's plane, relative to the frame's camera: n . p + offset is
    float offset = 0.0f; // the metres p is in front of it
    Vec3 center{};      // the reflector's middle, relative to the frame's camera
    Vec3 across{};      // unit, over half its width: |(p - center) . across| <= 1 on it
    Vec3 up{};          // and over half its height
    float fade = 0.0f;  // 1 near; 0 at the distance
    float distance = 0.0f; // metres from the camera to the nearest of it
    // Culling: through the mirrored eye and the reflector's edges (or, when
    // some of it is off screen or behind the camera, the edges of its box
    // on the screen: the tighter), and its plane.
    float planes[20]{};
    Mat4 view_proj;     // positions relative to the frame's camera to the mirrored view's clip space
    // What the reflector covers of the frame, in the frame's own
    // normalised device coordinates (x right, y up).
    float x0 = -1.0f, y0 = -1.0f, x1 = 1.0f, y1 = 1.0f;
};

// The reflector to mirror this frame: its index, or ~0u for none. `distance`:
// reflectors further than this from the camera get none. `last`: where last
// frame's chosen one's middle was (it keeps the view unless another covers
// k_mirror_takeover times as much), or null. `water_distance`: the distance
// for water's reflectors (under 0: `distance` for them too). `cover`: for
// each reflector (those past its end: no limit) the most of the screen it
// counts as covering, in the units of the box (all the screen: 4): what was
// seen of a water's surface, which its rectangle says little of (0: none
// seen, it gets no view).
u32 choose_reflector(std::span<const Reflector> reflectors, const View& view, float aspect, float distance,
                     const DVec3* last = nullptr, float water_distance = -1.0f, std::span<const float> cover = {});

// Glass panes' reflectors (Reflector::glass) joined, in place: those whose
// middles are further than `distance` plus their own size from the camera
// are dropped (all of them at 0), and those left that lie in one plane (the
// same way round, within k_glass_plane metres) become one rectangle round
// them all, its sides along the first's. The others keep their order. No
// allocation.
inline constexpr float k_glass_plane = 0.01f;
// A glass reflector gets a view only when its box covers more than this of
// the screen (all of it: 4; so 2%), and counts for this share of its cover
// against the others.
inline constexpr float k_glass_cover = 0.08f;
inline constexpr float k_glass_weight = 0.25f;
void join_glass(std::vector<Reflector>& reflectors, const View& view, float distance);

// The mirrored view of one reflector (on false: it faces away, is out of
// view or too far; `reflector` is left 0).
MirrorView mirror_view(const Reflector& reflector, const View& view, float aspect, float distance);

// Both: the view of the reflector chosen (its index in `reflector`).
MirrorView plan_mirror(std::span<const Reflector> reflectors, const View& view, float aspect, float distance,
                       const DVec3* last = nullptr, float water_distance = -1.0f, std::span<const float> cover = {});

// The view's culling planes as a frustum round its own eye (what
// bin_lights takes: positions relative to the mirrored camera).
geometry::Frustum mirror_frustum(const MirrorView& m);

// The pixels of a width x height mirror image the reflector covers (x, y,
// width, height; a pixel more all round, for filtering).
void mirror_scissor(const MirrorView& m, u32 width, u32 height, u32 out[4]);

} // namespace giant::render
