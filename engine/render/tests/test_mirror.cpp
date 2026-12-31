// A mirror's view (src/mirror.h): the camera mirrored in a reflector's plane.
#include "mirror.h"

#include "giant/render/renderer.h"
#include "giant_test.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

constexpr float k_aspect = 16.0f / 9.0f;

// A mirror 4 m wide and 2 m tall in the plane z = 0, facing +Z, its middle at `center`.
Reflector wall_mirror(const DVec3& center = {}) {
    Reflector r;
    r.center = center;
    r.across = {2.0f, 0.0f, 0.0f};
    r.up = {0.0f, 1.0f, 0.0f};
    return r;
}

// Clip space to normalised device coordinates and depth.
Vec3 projected(const Mat4& m, const Vec3& p) {
    const Vec4 c = m * Vec4{p.x, p.y, p.z, 1.0f};
    return {c.x / c.w, c.y / c.w, c.z / c.w};
}

bool inside(const MirrorView& m, const Vec3& p) {
    for (u32 i = 0; i < 5; ++i) {
        if (m.planes[i * 4] * p.x + m.planes[i * 4 + 1] * p.y + m.planes[i * 4 + 2] * p.z + m.planes[i * 4 + 3] < 0.0f) {
            return false;
        }
    }
    return true;
}

bool about(float a, float b, float within = 1e-4f) { return std::abs(a - b) <= within; }

} // namespace

GIANT_TEST("mirror: the mirrored camera stands behind the plane, turned, its image the reflection flipped") {
    View view;
    view.position = {70'000.3, 50.2, -20'000.0 + 3.0};
    const std::vector<Reflector> reflectors{wall_mirror({70'000.0, 50.0, -20'000.0})};
    const MirrorView m = plan_mirror(reflectors, view, k_aspect, 60.0f);
    GIANT_CHECK(m.on && m.reflector == 0);
    if (!m.on) {
        return;
    }
    // The camera 3 m in front: its mirrored eye 6 m behind it, looking back out.
    GIANT_CHECK(about(m.eye.x, 0.0f) && about(m.eye.y, 0.0f) && about(m.eye.z, -6.0f, 1e-3f));
    GIANT_CHECK(about(static_cast<float>(m.view.position.z - view.position.z), -6.0f, 1e-3f));
    const Vec3 forward = rotate(m.view.orientation, {0, 0, -1});
    const Vec3 right = rotate(m.view.orientation, {1, 0, 0});
    const Vec3 above = rotate(m.view.orientation, {0, 1, 0});
    GIANT_CHECK(about(forward.z, 1.0f) && about(right.x, -1.0f) && about(above.y, 1.0f));
    GIANT_CHECK(about(m.normal.z, 1.0f) && about(m.offset, 3.0f, 1e-3f));
    // A thing in front of the mirror (camera-relative): the frame's camera sees its
    // reflection, the thing's place mirrored in the plane, at some pixel; the mirrored
    // view draws the thing itself at that pixel flipped left to right.
    const Mat4 own = Renderer::view_projection(view, k_aspect);
    for (const Vec3& thing : {Vec3{0.4f, 0.3f, -1.0f}, Vec3{-1.2f, -0.5f, 2.0f}, Vec3{0.9f, 0.1f, 9.0f},
                              Vec3{9.0f, 0.1f, 2.0f}, Vec3{0.2f, 6.0f, 4.0f}}) {
        const Vec3 reflected{thing.x, thing.y, -6.0f - thing.z};
        const Vec3 seen = projected(own, reflected);
        const Vec3 drawn = projected(m.view_proj, thing);
        GIANT_CHECK(about(drawn.x, -seen.x, 1e-3f) && about(drawn.y, seen.y, 1e-3f));
        GIANT_CHECK(drawn.z > 0.0f && drawn.z < 1.0f);
        // Culling keeps it when its reflection shows in the glass: the ray from the camera to
        // the reflection crosses the plane within the reflector's rectangle.
        const float t = -3.0f / reflected.z;
        const bool in_glass = std::abs(reflected.x * t - m.center.x) <= 2.0f && std::abs(reflected.y * t - m.center.y) <= 1.0f;
        GIANT_CHECK(inside(m, thing) == in_glass);
    }
    // Depth: 1 at the plane (a margin in front of it), falling with the distance along a
    // ray; what lies behind the mirror is past 1 (clipped) and outside its culling.
    const Vec3 at_plane = projected(m.view_proj, {0.0f, 0.0f, -3.0f + k_mirror_margin});
    GIANT_CHECK(about(at_plane.z, 1.0f, 1e-4f));
    float last = 1.0f;
    for (float t = 0.1f; t < 500.0f; t *= 1.7f) {
        const Vec3 p = projected(m.view_proj, {0.05f * t, 0.02f * t, -3.0f + t});
        GIANT_CHECK(p.z < last && p.z > 0.0f);
        last = p.z;
    }
    GIANT_CHECK(projected(m.view_proj, {0.0f, 0.0f, -3.5f}).z > 1.0f);
    GIANT_CHECK(!inside(m, {0.0f, 0.0f, -3.5f}));
    // In front, but to the side of all the reflector shows: culled.
    GIANT_CHECK(!inside(m, {30.0f, 0.0f, 1.0f}) && !inside(m, {0.0f, 30.0f, 1.0f}));
    // The reflector's own measures: -1 to 1 across and up it.
    const Vec3 corner = m.center + Vec3{2.0f, 1.0f, 0.0f};
    GIANT_CHECK(about(dot(corner - m.center, m.across), 1.0f) && about(dot(corner - m.center, m.up), 1.0f));
    GIANT_CHECK(about(m.fade, 1.0f));
}

GIANT_TEST("mirror: a turned camera and a tilted mirror still meet pixel for pixel") {
    View view;
    view.position = {5.0, 2.0, 4.0};
    view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, 0.5f) * quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -0.2f);
    view.vertical_fov_degrees = 75.0f;
    Reflector r;
    r.center = {4.0, 1.0, 0.0};
    const Quat tilt = quat_from_axis_angle(normalize_or_zero(Vec3{1.0f, 0.3f, 0.0f}), 0.4f);
    r.across = rotate(tilt, {1.5f, 0.0f, 0.0f});
    r.up = rotate(tilt, {0.0f, 2.5f, 0.0f});
    const std::vector<Reflector> reflectors{r};
    const MirrorView m = plan_mirror(reflectors, view, k_aspect, 60.0f);
    GIANT_CHECK(m.on);
    if (!m.on) {
        return;
    }
    const Vec3 n = rotate(tilt, {0.0f, 0.0f, 1.0f});
    GIANT_CHECK(about(dot(n, m.normal), 1.0f));
    const Mat4 own = Renderer::view_projection(view, k_aspect);
    for (const Vec3& thing : {Vec3{0.0f, 0.5f, 1.0f}, Vec3{-2.0f, 1.0f, -1.0f}, Vec3{1.0f, -1.0f, 3.0f}}) {
        const float ahead = dot(m.normal, thing) + m.offset;
        if (!(ahead > 0.1f)) {
            continue;
        }
        const Vec3 reflected = thing - m.normal * (2.0f * ahead);
        const Vec3 seen = projected(own, reflected);
        const Vec3 drawn = projected(m.view_proj, thing);
        GIANT_CHECK(about(drawn.x, -seen.x, 2e-3f) && about(drawn.y, seen.y, 2e-3f));
    }
}

GIANT_TEST("mirror: none from behind, out of view, too far or with bad numbers; the one covering most wins") {
    View view;
    view.position = {0.0, 0.0, 3.0};
    std::vector<Reflector> reflectors{wall_mirror()};
    GIANT_CHECK(plan_mirror(reflectors, view, k_aspect, 60.0f).on);
    GIANT_CHECK(!plan_mirror({}, view, k_aspect, 60.0f).on);
    GIANT_CHECK(!plan_mirror(reflectors, view, k_aspect, 0.0f).on);
    GIANT_CHECK(!plan_mirror(reflectors, view, k_aspect, 2.5f).on); // 3 m off
    // Fading out over the last fifth of the distance.
    const float fade = plan_mirror(reflectors, view, k_aspect, 3.3f).fade;
    GIANT_CHECK(fade > 0.3f && fade < 0.6f);
    // From behind it; and in its own surface.
    view.position = {0.0, 0.0, -3.0};
    view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, k_pi);
    GIANT_CHECK(!plan_mirror(reflectors, view, k_aspect, 60.0f).on);
    view.position = {0.0, 0.0, 0.005};
    GIANT_CHECK(!plan_mirror(reflectors, view, k_aspect, 60.0f).on);
    // In front of it, looking away.
    view.position = {0.0, 0.0, 3.0};
    GIANT_CHECK(!plan_mirror(reflectors, view, k_aspect, 60.0f).on);
    // Looking at it, but it is off to the side of the view.
    view.orientation = {};
    reflectors[0].center = {40.0, 0.0, 0.0};
    GIANT_CHECK(!plan_mirror(reflectors, view, k_aspect, 60.0f).on);
    // Bad numbers and no size: left out, the good one after them found.
    reflectors[0] = wall_mirror();
    reflectors[0].across = {std::numeric_limits<float>::quiet_NaN(), 0.0f, 0.0f};
    reflectors.push_back(wall_mirror());
    reflectors[1].up = {0.0f, 0.0f, 0.0f};
    reflectors.push_back(wall_mirror());
    reflectors[2].up = {4.0f, 0.0f, 0.0f}; // along `across`: no height
    reflectors.push_back(wall_mirror({1.0e30, 0.0, 0.0}));
    GIANT_CHECK(!plan_mirror(reflectors, view, k_aspect, 60.0f).on);
    reflectors.push_back(wall_mirror());
    GIANT_CHECK(plan_mirror(reflectors, view, k_aspect, 60.0f).reflector == 4);
    // Two in view: the one covering more of the screen.
    reflectors.clear();
    reflectors.push_back(wall_mirror({-1.5, 0.0, 0.0}));
    reflectors[0].across = {0.25f, 0.0f, 0.0f};
    reflectors.push_back(wall_mirror({1.0, 0.0, 0.0}));
    reflectors[1].across = {1.0f, 0.0f, 0.0f};
    GIANT_CHECK(plan_mirror(reflectors, view, k_aspect, 60.0f).reflector == 1);
    std::swap(reflectors[0], reflectors[1]);
    GIANT_CHECK(plan_mirror(reflectors, view, k_aspect, 60.0f).reflector == 0);
    // A slanted `up` is straightened: the plane is across's and up's all the same.
    Reflector slanted = wall_mirror();
    slanted.up = {0.7f, 1.0f, 0.0f};
    const MirrorView m = plan_mirror(std::vector<Reflector>{slanted}, view, k_aspect, 60.0f);
    GIANT_CHECK(m.on && about(m.normal.z, 1.0f) && about(m.up.x, 0.0f) && about(m.up.y, 1.0f));
}

GIANT_TEST("mirror: the image is drawn only where the reflector is on screen, flipped") {
    View view;
    view.position = {0.0, 0.0, 6.0};
    // A small mirror left of the middle, above it.
    Reflector r = wall_mirror({-2.0, 1.0, 0.0});
    r.across = {0.5f, 0.0f, 0.0f};
    r.up = {0.0f, 0.5f, 0.0f};
    const MirrorView m = plan_mirror(std::vector<Reflector>{r}, view, k_aspect, 60.0f);
    GIANT_CHECK(m.on && m.x1 < 0.0f && m.y0 > 0.0f);
    u32 box[4];
    mirror_scissor(m, 320, 180, box);
    // Left on screen: right in the image; above: above. A pixel more all round.
    GIANT_CHECK(box[0] > 160 && box[0] + box[2] <= 320 && box[1] < 90 && box[1] + box[3] <= 90);
    const float left = (0.5f - 0.5f * m.x1) * 320.0f;
    const float wide = (m.x1 - m.x0) * 0.5f * 320.0f;
    GIANT_CHECK(static_cast<float>(box[0]) <= left - 1.0f && static_cast<float>(box[0]) > left - 3.0f);
    GIANT_CHECK(static_cast<float>(box[2]) >= wide + 2.0f && static_cast<float>(box[2]) <= wide + 4.0f);
    // Crossing the plane the camera stands in (the camera over a floor): the screen up to
    // the floor's far edge, a metre down 20 m off (just under the horizon), no more.
    Reflector floor;
    floor.center = {0.0, -1.0, 6.0};
    floor.across = {20.0f, 0.0f, 0.0f};
    floor.up = {0.0f, 0.0f, -20.0f};
    const MirrorView f = plan_mirror(std::vector<Reflector>{floor}, view, k_aspect, 60.0f);
    GIANT_CHECK(f.on && about(f.normal.y, 1.0f));
    mirror_scissor(f, 320, 180, box);
    GIANT_CHECK(box[0] == 0 && box[2] == 320 && box[1] > 92 && box[1] < 98 && box[1] + box[3] == 180);
    GIANT_CHECK(about(f.x0, -1.0f) && about(f.x1, 1.0f) && about(f.y0, -1.0f) && f.y1 < -0.05f && f.y1 > -0.12f);
    // Looking down at it: all of the screen.
    view.orientation = quat_from_axis_angle({1.0f, 0.0f, 0.0f}, -1.2f);
    const MirrorView down = plan_mirror(std::vector<Reflector>{floor}, view, k_aspect, 60.0f);
    mirror_scissor(down, 320, 180, box);
    GIANT_CHECK(down.on && box[0] == 0 && box[1] == 0 && box[2] == 320 && box[3] == 180);
}

GIANT_TEST("mirror: water's reflectors go by their own distance; the view says it is water's") {
    View view;
    view.position = {0.0, 2.0, 0.0};
    // A wall mirror 20 m ahead and a lake's surface under the camera.
    std::vector<Reflector> reflectors{wall_mirror({0.0, 2.0, -20.0})};
    Reflector lake;
    lake.center = {0.0, 0.0, -30.0};
    lake.across = {40.0f, 0.0f, 0.0f};
    lake.up = {0.0f, 0.0f, -40.0f};
    lake.water = true;
    reflectors.push_back(lake);
    // One distance for both (none given for water): the lake covers more.
    MirrorView m = plan_mirror(reflectors, view, k_aspect, 60.0f);
    GIANT_CHECK(m.on && m.reflector == 1 && m.water && about(m.normal.y, 1.0f) && about(m.offset, 2.0f, 1e-3f));
    // Water's own: none at 0 (the mirror then), its own reach otherwise.
    m = plan_mirror(reflectors, view, k_aspect, 60.0f, nullptr, 0.0f);
    GIANT_CHECK(m.on && m.reflector == 0 && !m.water);
    m = plan_mirror(reflectors, view, k_aspect, 10.0f, nullptr, 150.0f);
    GIANT_CHECK(m.on && m.reflector == 1 && m.water && about(m.fade, 1.0f));
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 10.0f, nullptr, 1.0f) == ~0u);
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 0.0f, nullptr, 150.0f) == 1);
    // No more of the screen than was seen of it: the mirror takes the view from a
    // water hardly seen, and all of it from one not seen at all.
    const std::vector<float> seen_little{4.0f, 0.01f};
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, nullptr, 150.0f, seen_little) == 0);
    const std::vector<float> seen_none{4.0f, 0.0f};
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 0.0f, nullptr, 150.0f, seen_none) == ~0u);
    const std::vector<float> seen_all{4.0f, 4.0f};
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, nullptr, 150.0f, seen_all) == 1);
    // A sea's square follows the camera: kept as last frame's by its level near where it was.
    const DVec3 was{3.0, 0.0, -28.0};
    reflectors[0] = wall_mirror({0.0, 2.0, -20.0});
    reflectors[0].across = {1.2f, 0.0f, 0.0f};
    const std::vector<float> seen_like{4.0f, 0.018f}; // (the mirror covers 0.020: more, but not a quarter more)
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, nullptr, 150.0f, seen_like) == 0);
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, &was, 150.0f, seen_like) == 1);
    // Under the water: none (it reflects on its upper side).
    view.position = {0.0, -1.0, 0.0};
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 0.0f, nullptr, 150.0f) == ~0u);
}

GIANT_TEST("mirror: a reflector partly off screen culls by its box on the screen, not its far edges") {
    View view;
    view.position = {0.0, 2.0, 0.0};
    // A sea's square, kilometres across, under the camera.
    Reflector sea;
    sea.center = {0.0, 0.0, 0.0};
    sea.across = {8192.0f, 0.0f, 0.0f};
    sea.up = {0.0f, 0.0f, -8192.0f};
    sea.water = true;
    const MirrorView m = mirror_view(sea, view, k_aspect, 150.0f);
    GIANT_CHECK(m.on && m.water);
    // Ahead of the camera over the water: kept. Behind it, or far to the side of the
    // view, though over the square: culled (the planes through its edges would keep both).
    GIANT_CHECK(inside(m, {0.0f, 3.0f, -30.0f}) && inside(m, {10.0f, 1.0f, -40.0f}));
    GIANT_CHECK(!inside(m, {0.0f, 3.0f, 30.0f}) && !inside(m, {200.0f, 3.0f, -30.0f}));
    GIANT_CHECK(!inside(m, {0.0f, -5.0f, -30.0f})); // under the water
    // What the frame's camera sees mirrored in the water is inside: a point over the
    // water, its reflection on screen below the horizon.
    const Mat4 own = Renderer::view_projection(view, k_aspect);
    for (const Vec3& thing : {Vec3{0.0f, 4.0f, -25.0f}, Vec3{-20.0f, 8.0f, -60.0f}, Vec3{30.0f, 2.0f, -80.0f}}) {
        const Vec3 reflected{thing.x, -4.0f - thing.y, thing.z}; // (the plane 2 m under the camera)
        const Vec3 seen = projected(own, reflected);
        if (std::abs(seen.x) < 0.98f && std::abs(seen.y) < 0.98f) {
            GIANT_CHECK(inside(m, thing));
            const Vec3 drawn = projected(m.view_proj, thing);
            GIANT_CHECK(about(drawn.x, -seen.x, 2e-3f) && about(drawn.y, seen.y, 2e-3f));
        }
    }
    // A mirror all on screen keeps the planes through its edges (tighter for a turned one).
    view.position = {0.0, 0.0, 3.0};
    const MirrorView wall = mirror_view(wall_mirror(), view, k_aspect, 60.0f);
    GIANT_CHECK(wall.on && inside(wall, {0.0f, 0.0f, 1.0f}) && !inside(wall, {30.0f, 0.0f, 1.0f}));
}

GIANT_TEST("mirror: last frame's reflector keeps the view until another covers a quarter more") {
    View view;
    view.position = {0.0, 0.0, 6.0};
    std::vector<Reflector> reflectors;
    reflectors.push_back(wall_mirror({-2.0, 0.0, 0.0}));
    reflectors[0].across = {1.0f, 0.0f, 0.0f};
    reflectors.push_back(wall_mirror({2.0, 0.0, 0.0}));
    reflectors[1].across = {1.1f, 0.0f, 0.0f}; // a tenth more
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f) == 1);
    const DVec3 first = reflectors[0].center;
    const DVec3 second = reflectors[1].center;
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, &first) == 0);
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, &second) == 1);
    GIANT_CHECK(plan_mirror(reflectors, view, k_aspect, 60.0f, &first).reflector == 0);
    // Half as much again: it takes the view.
    reflectors[1].across = {1.5f, 0.0f, 0.0f};
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, &first) == 1);
    // Last frame's gone (or no longer one that gets a view): the one covering most.
    reflectors[1].across = {1.1f, 0.0f, 0.0f};
    const DVec3 gone{50.0, 0.0, 0.0};
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, &gone) == 1);
    reflectors[0].up = {0.0f, 0.0f, 0.0f};
    GIANT_CHECK(choose_reflector(reflectors, view, k_aspect, 60.0f, &first) == 1);
    GIANT_CHECK(choose_reflector({}, view, k_aspect, 60.0f, &first) == ~0u);
    // One reflector's view, whichever was chosen (each eye of two makes its own).
    const MirrorView m = mirror_view(reflectors[1], view, k_aspect, 60.0f);
    GIANT_CHECK(m.on && m.reflector == 0 && about(m.offset, 6.0f, 1e-3f));
    GIANT_CHECK(!mirror_view(reflectors[0], view, k_aspect, 60.0f).on);
}

GIANT_TEST("mirror: its culling as a frustum round its own eye keeps what its planes keep") {
    View view;
    view.position = {0.5, 0.2, 3.0};
    const MirrorView m = mirror_view(wall_mirror(), view, k_aspect, 60.0f);
    GIANT_CHECK(m.on);
    const geometry::Frustum f = mirror_frustum(m);
    u32 kept = 0;
    for (const Vec3& p : {Vec3{0.0f, 0.0f, 1.0f}, Vec3{-1.0f, 0.5f, 4.0f}, Vec3{30.0f, 0.0f, 1.0f}, Vec3{0.0f, -20.0f, 2.0f},
                          Vec3{0.0f, 0.0f, -3.5f}, Vec3{3.0f, 1.0f, 8.0f}}) {
        const bool in = geometry::sphere_in_frustum(f, p - m.eye, 0.0f);
        GIANT_CHECK(in == inside(m, p));
        kept += in ? 1u : 0u;
    }
    GIANT_CHECK(kept >= 2 && kept <= 4);
    // A lamp just outside it reaches in by its range.
    GIANT_CHECK(!geometry::sphere_in_frustum(f, Vec3{0.0f, 0.0f, -3.5f} - m.eye, 0.1f));
    GIANT_CHECK(geometry::sphere_in_frustum(f, Vec3{0.0f, 0.0f, -3.5f} - m.eye, 1.0f));
}

GIANT_TEST("mirror: a big lake seen from just over it mirrors what stands across it") {
    // The valley gate's basin lake (640 x 414 m round its shore, level 28) from 3 m over it, looking across.
    Reflector lake;
    lake.center = {55.5, 28.023, -35.5};
    lake.across = {320.0f, 0.0f, 0.0f};
    lake.up = {0.0f, 0.0f, -207.0f};
    lake.water = true;
    View view;
    view.position = {-250.0, 31.0, -95.0};
    const double dx = 100.0, dy = -3.0, dz = 35.0;
    const float yaw = static_cast<float>(std::atan2(-dx, -dz));
    const float pitch = static_cast<float>(std::atan2(dy, std::sqrt(dx * dx + dz * dz)));
    view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, yaw) * quat_from_axis_angle({1.0f, 0.0f, 0.0f}, pitch);
    const MirrorView m = mirror_view(lake, view, k_aspect, 150.0f);
    GIANT_CHECK(m.on && m.water);
    GIANT_CHECK(m.fade == 1.0f && about(m.offset, 2.977f, 1e-3f)); // (over the lake: the nearest of it under the camera)
    const Mat4 own = Renderer::view_projection(view, k_aspect);
    // Posts' tops across the lake, and a hill's: in the mirrored view, where the frame sees their reflections.
    for (const DVec3 world : {DVec3{-193.4, 43.0, -75.1}, DVec3{-137.0, 40.0, -55.4}, DVec3{-100.0, 60.0, 40.0}}) {
        const Vec3 thing{static_cast<float>(world.x - view.position.x), static_cast<float>(world.y - view.position.y),
                         static_cast<float>(world.z - view.position.z)};
        const Vec3 reflected{thing.x, static_cast<float>(2.0 * (28.023 - view.position.y)) - thing.y, thing.z};
        const Vec3 seen = projected(own, reflected);
        const Vec3 drawn = projected(m.view_proj, thing);
        GIANT_CHECK(inside(m, thing));
        GIANT_CHECK(about(drawn.x, -seen.x, 2e-3f) && about(drawn.y, seen.y, 2e-3f) && drawn.z > 0.0f && drawn.z < 1.0f);
    }
}

GIANT_TEST("mirror: glass panes in one plane join into one reflector; far ones and all with no distance drop") {
    View view;
    view.position = {0.0, 1.0, 5.0};
    const auto pane = [](double x, double y, double z = 0.0) {
        Reflector r;
        r.center = {x, y, z};
        r.across = {1.0f, 0.0f, 0.0f};
        r.up = {0.0f, 0.5f, 0.0f};
        r.glass = true;
        return r;
    };
    // A mirror, three panes of one face (the last a pane's thickness off the plane: its own), one
    // the other way round, one far off.
    Reflector back = pane(0.0, 1.0);
    back.across = {-1.0f, 0.0f, 0.0f};
    std::vector<Reflector> all{wall_mirror({50.0, 0.0, 0.0}), pane(-3.0, 1.0), pane(3.0, 3.0), back, pane(0.0, 1.0, 0.05), pane(500.0, 1.0)};
    std::vector<Reflector> none = all;
    join_glass(all, view, 60.0f);
    GIANT_CHECK(all.size() == 4);
    if (all.size() == 4) {
        GIANT_CHECK(!all[0].glass && all[0].center.x == 50.0);
        // The two panes' box: x -4 to 4, y 0.5 to 3.5.
        GIANT_CHECK(all[1].glass && std::abs(all[1].center.x) < 1e-4 && std::abs(all[1].center.y - 2.0) < 1e-4 && all[1].center.z == 0.0);
        GIANT_CHECK(about(all[1].across.x, 4.0f) && about(all[1].up.y, 1.5f));
        GIANT_CHECK(all[2].glass && about(all[2].across.x, -1.0f)); // facing the other way: its own
        GIANT_CHECK(all[3].glass && all[3].center.z == 0.05 && about(all[3].across.x, 1.0f));
        // The joined one gets a view as a mirror does.
        const MirrorView m = mirror_view(all[1], view, k_aspect, 60.0f);
        GIANT_CHECK(m.on && about(m.offset, 5.0f));
    }
    // A window gets the view only past a sliver of the screen, and a mirror a third its cover comes first.
    Reflector window = pane(0.0, 1.0);
    window.across = {3.0f, 0.0f, 0.0f};
    window.up = {0.0f, 1.0f, 0.0f};
    Reflector small = wall_mirror({0.0, 1.0, 0.0});
    small.across = {1.0f, 0.0f, 0.0f};
    const std::vector<Reflector> both{window, small};
    GIANT_CHECK(choose_reflector(both, view, k_aspect, 60.0f) == 1);
    GIANT_CHECK(choose_reflector(std::span<const Reflector>(both.data(), 1), view, k_aspect, 60.0f) == 0);
    Reflector sliver = pane(0.0, 1.0);
    sliver.across = {0.05f, 0.0f, 0.0f};
    GIANT_CHECK(choose_reflector(std::span<const Reflector>(&sliver, 1), view, k_aspect, 60.0f) == ~0u);
    join_glass(none, view, 0.0f);
    GIANT_CHECK(none.size() == 1 && !none[0].glass);
}
