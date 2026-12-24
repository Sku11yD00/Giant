// Lamps hidden behind walls (src/light_occlusion.h): a finished frame's depth
// pyramid on the CPU leaves out lights whose whole reach it hid.
#include "light_occlusion.h"
#include "lights.h"
#include "local_shadows.h"

#include "giant/render/renderer.h"
#include "giant_test.h"

#include <cmath>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

constexpr u32 k_width = 1024; // the HZB's level 0 (a 1600 x 900 window's)
constexpr u32 k_height = 512;
constexpr u32 k_levels = 11;
constexpr float k_aspect = 1600.0f / 900.0f;

// A snapshot from `view` of walls `wall` metres away all round the view
// (depth = near / distance; 0 where `sky`), every level alike.
DepthSnapshot wall_ahead(const View& view, float wall, bool sky = false) {
    DepthSnapshot s;
    s.valid = true;
    s.camera = view.position;
    s.view = view_from_orientation(view.orientation);
    const float fov = degrees_to_radians(view.vertical_fov_degrees);
    s.p11 = 1.0f / std::tan(fov * 0.5f);
    s.p00 = s.p11 / k_aspect;
    s.near_plane = view.near_plane;
    s.width = k_width;
    s.height = k_height;
    s.levels = k_levels;
    s.first = light_occlusion_first_level(k_width, k_height, k_levels);
    s.depths.assign(light_occlusion_texels(k_width, k_height, s.first, k_levels),
                    sky ? 0.0f : view.near_plane / wall);
    return s;
}

bool hidden(const DepthSnapshot& s, const DVec3& camera, const DVec3& at, float r) {
    return light_hidden(s, camera, to_camera_relative(at, camera), r);
}

LocalLight lamp(const DVec3& p, float range) {
    LocalLight l;
    l.position = p;
    l.range = range;
    l.shadow_id = 7;
    return l;
}

} // namespace

GIANT_TEST("light occlusion: the coarse levels copied") {
    const u32 first = light_occlusion_first_level(k_width, k_height, k_levels);
    GIANT_CHECK(first == 3); // 128 x 64
    GIANT_CHECK(light_occlusion_offset(k_width, k_height, first) ==
                u64{1024 * 512} + 512 * 256 + 256 * 128);
    GIANT_CHECK(light_occlusion_texels(k_width, k_height, first, k_levels) ==
                u64{128 * 64} + 64 * 32 + 32 * 16 + 16 * 8 + 8 * 4 + 4 * 2 + 2 * 1 + 1);
    GIANT_CHECK(light_occlusion_first_level(64, 32, 7) == 0);
    GIANT_CHECK(light_occlusion_first_level(4096, 2048, 13) == 5);
}

GIANT_TEST("light occlusion: a lamp wholly behind a wall is hidden, one before it or through it is not") {
    const View view{}; // at the origin looking down -z
    const DepthSnapshot s = wall_ahead(view, 5.0f);
    GIANT_CHECK(hidden(s, view.position, {0.0, 0.0, -20.0}, 3.0f));   // the room behind
    GIANT_CHECK(hidden(s, view.position, {2.0, -1.0, -40.0}, 9.0f));
    GIANT_CHECK(!hidden(s, view.position, {0.0, 0.0, -3.0}, 1.0f));   // this side of the wall
    GIANT_CHECK(!hidden(s, view.position, {0.0, 0.0, -9.0}, 5.0f));   // reaching through to this side
    GIANT_CHECK(!hidden(s, view.position, {0.0, 0.0, 2.0}, 3.0f));    // round the camera, behind it
    // Behind the camera: not in that view at all.
    GIANT_CHECK(!hidden(s, view.position, {0.0, 0.0, 20.0}, 3.0f));
    // Crossing the edge of that frame's view: what it did not see may show now.
    GIANT_CHECK(!hidden(s, view.position, {60.0, 0.0, -30.0}, 5.0f));
    // The sky there: nothing hides it.
    const DepthSnapshot open = wall_ahead(view, 5.0f, true);
    GIANT_CHECK(!hidden(open, view.position, {0.0, 0.0, -20.0}, 3.0f));
    // Broken numbers: never hidden.
    GIANT_CHECK(!hidden(s, view.position, {0.0, 0.0, -20.0}, std::nanf("")));
    GIANT_CHECK(!hidden(s, view.position, {0.0, std::nan(""), -20.0}, 3.0f));
    DepthSnapshot none = s;
    none.valid = false;
    GIANT_CHECK(!hidden(none, view.position, {0.0, 0.0, -20.0}, 3.0f));
    none = s;
    none.depths.resize(3); // (shorter than its levels: a copy of another size)
    GIANT_CHECK(!hidden(none, view.position, {0.0, 0.0, -20.0}, 3.0f));
}

GIANT_TEST("light occlusion: a doorway in the wall shows the lamp behind it") {
    const View view{};
    DepthSnapshot s = wall_ahead(view, 5.0f);
    // A gap round the middle of the screen at every level (as the pyramid keeps the farthest:
    // a hole in a texel makes the coarser texels over it see through too).
    for (u32 level = s.first; level < s.levels; ++level) {
        const u32 w = std::max(k_width >> level, 1u), h = std::max(k_height >> level, 1u);
        const u64 base = light_occlusion_texels(k_width, k_height, s.first, level);
        const u32 x = w / 2, y = h / 2;
        s.depths[base + u64{y} * w + x] = 0.0f;
        if (x > 0) s.depths[base + u64{y} * w + x - 1] = 0.0f;
    }
    GIANT_CHECK(!hidden(s, view.position, {0.0, 0.0, -20.0}, 3.0f));   // seen through the doorway
    GIANT_CHECK(hidden(s, view.position, {-25.0, 8.0, -40.0}, 3.0f));  // off to the side: still hidden
}

GIANT_TEST("light occlusion: the camera gone on since the copy widens the test, gone far stops it") {
    const View view{};
    const DepthSnapshot s = wall_ahead(view, 5.0f);
    // Its nearest point 0.5 m behind the wall: hidden from where the copy was drawn...
    GIANT_CHECK(hidden(s, view.position, {0.0, 0.0, -8.5}, 3.0f));
    // ...not once the camera has come 0.4 m on (that far could open a view round a corner).
    const DVec3 on{0.3, 0.0, -0.26};
    GIANT_CHECK(!hidden(s, on, {0.0, 0.0, -8.5}, 3.0f));
    // A room far behind stays hidden a step on; a camera far from the copy tests nothing.
    GIANT_CHECK(hidden(s, on, {0.0, 0.0, -30.0}, 3.0f));
    GIANT_CHECK(!hidden(s, {0.0, 0.0, -(k_light_occlusion_reach + 0.5)}, {0.0, 0.0, -30.0}, 3.0f));
    // Far out in the world (positions in double): the same answers.
    View far = view;
    far.position = {9.0e7, 120.0, -4.0e7};
    const DepthSnapshot fs = wall_ahead(far, 5.0f);
    GIANT_CHECK(hidden(fs, far.position, far.position + DVec3{0.0, 0.0, -20.0}, 3.0f));
    GIANT_CHECK(!hidden(fs, far.position, far.position + DVec3{0.0, 0.0, -3.0}, 1.0f));
}

GIANT_TEST("light occlusion: stepping out past a wall's edge near the eye hides nothing behind it") {
    // A door's jamb 0.4 m ahead covers the left of the view; past its edge, the room 20 m off.
    const View view{};
    DepthSnapshot s = wall_ahead(view, 20.0f);
    for (u32 level = s.first; level < s.levels; ++level) {
        const u32 w = std::max(k_width >> level, 1u), h = std::max(k_height >> level, 1u);
        const u64 base = light_occlusion_texels(k_width, k_height, s.first, level);
        for (u32 y = 0; y < h; ++y) {
            for (u32 x = 0; x < w; ++x) {
                // (Coarse texels across the edge keep the farthest: the room's.)
                if ((x + 1) * 2 <= w) s.depths[base + u64{y} * w + x] = view.near_plane / 0.4f;
            }
        }
    }
    // A lamp in the room behind the jamb: hidden from where the copy was drawn...
    const DVec3 at{-1.5, 0.0, -6.0};
    GIANT_CHECK(hidden(s, view.position, at, 0.6f));
    // ...not once the camera has stepped 5 cm (two frames' walk) out towards the edge, nor more.
    for (const double step : {0.05, 0.1, 0.2}) GIANT_CHECK(!hidden(s, {step, 0.0, 0.0}, at, 0.6f));
    // A lamp far behind a wall 5 m off stays hidden a step on (its parallax is small).
    const DepthSnapshot far_wall = wall_ahead(view, 5.0f);
    GIANT_CHECK(hidden(far_wall, {0.05, 0.0, 0.0}, {0.0, 0.0, -30.0}, 3.0f));
}

GIANT_TEST("light occlusion: a turned camera's copy is used the way it looked") {
    View view;
    view.orientation = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, degrees_to_radians(90.0f)); // looking down -x
    const DepthSnapshot s = wall_ahead(view, 5.0f);
    GIANT_CHECK(hidden(s, view.position, {-20.0, 0.0, 0.0}, 3.0f));
    GIANT_CHECK(!hidden(s, view.position, {0.0, 0.0, -20.0}, 3.0f)); // where it did not look
    GIANT_CHECK(!hidden(s, view.position, {-3.0, 0.0, 0.0}, 1.0f));
}

GIANT_TEST("light occlusion: binning leaves hidden lamps out of shading and shadows") {
    const View view{};
    const Mat4 vp = Renderer::view_projection(view, k_aspect);
    const geometry::Frustum frustum = geometry::frustum_from_view_projection(vp);
    const DepthSnapshot s = wall_ahead(view, 5.0f);
    // A lamp before the wall, three in rooms behind it, a merged group of far lamps behind a hill.
    std::vector<LocalLight> lights = {lamp({0.0, 1.0, -3.0}, 2.0f), lamp({-4.0, 0.0, -15.0}, 4.0f),
                                      lamp({0.0, 0.0, -15.0}, 4.0f), lamp({4.0, 0.0, -15.0}, 4.0f)};
    for (int i = 0; i < 6; ++i) lights.push_back(lamp({double(i) * 2.0, 0.0, -600.0}, 3.0f));
    LightBins bins;
    bin_lights(lights, view, k_aspect, frustum, bins);
    const usize all = bins.lights.size();
    GIANT_CHECK(all >= 5 && bins.hidden == 0);
    bin_lights(lights, view, k_aspect, frustum, bins, &s);
    GIANT_CHECK(bins.lights.size() == 1 && bins.sources[0] == 0);
    GIANT_CHECK(bins.hidden == all - 1);
    // No copy (or an unusable one): as before.
    DepthSnapshot none = s;
    none.valid = false;
    bin_lights(lights, view, k_aspect, frustum, bins, &none);
    GIANT_CHECK(bins.lights.size() == all && bins.hidden == 0);
}

GIANT_TEST("light occlusion: a lamp whose sphere reaches through the wall is hidden by its lit box, and binned by it") {
    const View view{};
    const Mat4 vp = Renderer::view_projection(view, k_aspect);
    const geometry::Frustum frustum = geometry::frustum_from_view_projection(vp);
    const DepthSnapshot s = wall_ahead(view, 5.0f);
    // A lamp in the room behind the wall (from 6 m to 20 m away) whose 12 m reach comes through
    // the wall to 3 m from the camera.
    std::vector<LocalLight> lights = {lamp({0.0, 0.0, -15.0}, 12.0f)};
    lights[0].shadow_near = 0.1f;
    LocalShadows shadows(64);
    const std::vector<ShadowCandidate> wanted = {{0, &lights[0]}};
    shadows.plan(wanted, view.position, {}, false, 24);
    const std::vector<LocalShadows::Face> faces = shadows.draws();
    GIANT_CHECK(faces.size() == 6);
    std::vector<float> room;
    for (usize i = 0; i < faces.size(); ++i) room.insert(room.end(), {-4.0f, -1.0f, -5.0f, 4.0f, 2.0f, 8.5f});
    LightBins bins;
    bin_lights(lights, view, k_aspect, frustum, bins, &s, &shadows);
    GIANT_CHECK(bins.lights.size() == 1 && bins.hidden == 0); // no lit box yet: its sphere
    shadows.read_bounds(shadows.frame(), faces, room);
    bin_lights(lights, view, k_aspect, frustum, bins, &s, &shadows);
    GIANT_CHECK(bins.lights.empty() && bins.hidden == 1 && bins.hidden_shadows.size() == 1);
    // The room opened to this side (its box reaching past the wall): shaded, in fewer
    // clusters than its sphere took.
    LightBins by_sphere;
    bin_lights(lights, view, k_aspect, frustum, by_sphere);
    std::vector<float> open;
    for (usize i = 0; i < faces.size(); ++i) open.insert(open.end(), {-2.0f, -1.0f, -5.0f, 2.0f, 2.0f, 12.0f});
    shadows.read_bounds(shadows.frame(), faces, open);
    bin_lights(lights, view, k_aspect, frustum, bins, &s, &shadows);
    GIANT_CHECK(bins.lights.size() == 1 && bins.hidden == 0);
    std::printf("    clusters: box %zu, sphere %zu\n", bins.entries.size(), by_sphere.entries.size());
    GIANT_CHECK(!bins.entries.empty() && bins.entries.size() < by_sphere.entries.size());
    // Shading is told the box (from the light): it lights nothing outside.
    GIANT_CHECK(bins.lights[0].boxed == 1u && by_sphere.lights[0].boxed == 0u);
    GIANT_CHECK(bins.lights[0].box_lo[2] < -5.0f && bins.lights[0].box_lo[2] > -5.5f);
    GIANT_CHECK(bins.lights[0].box_hi[0] > 2.0f && bins.lights[0].box_hi[0] < 2.5f);
    // Without lit boxes (light occlusion off): its sphere.
    bin_lights(lights, view, k_aspect, frustum, bins, &s, nullptr);
    GIANT_CHECK(bins.entries.size() == by_sphere.entries.size());
}

GIANT_TEST("light occlusion: a box wholly behind the wall is hidden, one reaching this side or off the view is not") {
    const View view{};
    const DepthSnapshot s = wall_ahead(view, 5.0f);
    const auto box = [&](const Vec3& lo, const Vec3& hi) { return light_hidden_box(s, view.position, lo, hi); };
    GIANT_CHECK(box({-3.0f, -1.0f, -20.0f}, {3.0f, 2.0f, -6.0f}));
    GIANT_CHECK(!box({-3.0f, -1.0f, -20.0f}, {3.0f, 2.0f, -4.5f}));   // through the wall
    GIANT_CHECK(!box({-3.0f, -1.0f, -20.0f}, {3.0f, 2.0f, 1.0f}));    // round the camera
    GIANT_CHECK(!box({-80.0f, -1.0f, -20.0f}, {3.0f, 2.0f, -6.0f}));  // past that frame's view
    GIANT_CHECK(!box({3.0f, 0.0f, -20.0f}, {-3.0f, 2.0f, -6.0f}));    // empty
    GIANT_CHECK(!box({-3.0f, -1.0f, -20.0f}, {3.0f, std::nanf(""), -6.0f}));
    // Gone on 20 cm since: widened (by the way gone, and that again for parallax at its far
    // side), still behind; not when that brings it through.
    const DVec3 on{0.0, 0.0, -0.2};
    GIANT_CHECK(light_hidden_box(s, on, {-3.0f, -1.0f, -17.0f}, {3.0f, 2.0f, -6.3f}));
    GIANT_CHECK(!light_hidden_box(s, on, {-3.0f, -1.0f, -17.0f}, {3.0f, 2.0f, -5.5f}));
    // Gone 5 m: not used.
    GIANT_CHECK(!light_hidden_box(s, DVec3{0.0, 0.0, 5.0}, {-3.0f, -1.0f, -40.0f}, {3.0f, 2.0f, -30.0f}));
}
