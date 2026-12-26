// Local light shadow tiles (src/local_shadows.h): which lights keep tiles,
// which faces are drawn when, and that a face's matrix finds the texels
// shaders/lights.slang reads.
#include "local_shadows.h"

#include "giant_test.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <random>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

using Boxes = std::vector<std::pair<DVec3, DVec3>>;

LocalLight lamp(u32 id, const DVec3& p, LightKind kind = LightKind::point) {
    LocalLight l;
    l.position = p;
    l.range = 5.0f;
    l.kind = kind;
    l.shadow_id = id;
    return l;
}

std::vector<ShadowCandidate> candidates(const std::vector<LocalLight>& lights) {
    std::vector<ShadowCandidate> out;
    for (u32 i = 0; i < lights.size(); ++i) out.push_back({i, &lights[i]});
    return out;
}

void plan(LocalShadows& s, const std::vector<LocalLight>& lights, u32 budget = 24, const Boxes& changed = {},
          bool all = false) {
    s.plan(candidates(lights), DVec3{}, changed, all, budget);
}

// Small tiles for lights further than 6 of their ranges (a point light's).
void small_from_six(LocalShadows& s) {
    s.pixel_angle = (1.0f + 4.0f / 128.0f) / (128.0f * 6.0f);
}

const LocalShadows::Shadowed* shadowed(const LocalShadows& s, u32 light) {
    for (const LocalShadows::Shadowed& x : s.shadowed())
        if (x.light == light) return &x;
    return nullptr;
}

struct LightShadowRight {
    Vec3 v;
    explicit LightShadowRight(const float (&r)[3]) : v{r[0], r[1], r[2]} {}
};

} // namespace

GIANT_TEST("local shadows: a spot takes one tile, a point light six; drawn once, then kept") {
    LocalShadows s(16);
    std::vector<LocalLight> lights{lamp(7, {0.0, 2.0, 0.0}), lamp(9, {10.0, 2.0, 0.0}, LightKind::spot)};
    plan(s, lights);
    GIANT_CHECK(s.draws().size() == 7);
    GIANT_CHECK(s.tiles_used() == 7);
    GIANT_CHECK(s.waiting() == 0);
    GIANT_CHECK(s.shadowed().size() == 2);
    const LocalShadows::Shadowed* p = shadowed(s, 0);
    const LocalShadows::Shadowed* q = shadowed(s, 1);
    GIANT_CHECK(p != nullptr && p->record.drawn == 0x3fu);
    GIANT_CHECK(q != nullptr && q->record.drawn == 0x1u);
    GIANT_CHECK(p != nullptr && q != nullptr && p->record.tile != q->record.tile);
    // The faces drawn are the light's tiles, in face order.
    for (u32 f = 0; f < 6 && p != nullptr; ++f) GIANT_CHECK(s.draws()[f].tile == p->record.tile + f * 4); // (in quarter tiles)
    plan(s, lights);
    GIANT_CHECK(s.draws().empty());
    GIANT_CHECK(s.shadowed().size() == 2 && s.tiles_used() == 7);
}

GIANT_TEST("local shadows: a few faces a frame, nearest lights first; undrawn lights shine unshadowed") {
    LocalShadows s(32);
    std::vector<LocalLight> lights{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {20.0, 0.0, 0.0}), lamp(3, {40.0, 0.0, 0.0})};
    plan(s, lights, 8);
    GIANT_CHECK(s.draws().size() == 8);
    GIANT_CHECK(s.waiting() == 10);
    GIANT_CHECK(s.shadowed().size() == 2); // the third has nothing drawn yet
    GIANT_CHECK(shadowed(s, 0) != nullptr && shadowed(s, 0)->record.drawn == 0x3fu);
    GIANT_CHECK(shadowed(s, 1) != nullptr && shadowed(s, 1)->record.drawn == 0x3u);
    GIANT_CHECK(shadowed(s, 2) == nullptr);
    plan(s, lights, 8);
    GIANT_CHECK(s.draws().size() == 8 && s.waiting() == 2);
    GIANT_CHECK(shadowed(s, 1) != nullptr && shadowed(s, 1)->record.drawn == 0x3fu);
    GIANT_CHECK(shadowed(s, 2) != nullptr && shadowed(s, 2)->record.drawn == 0xfu);
    plan(s, lights, 8);
    GIANT_CHECK(s.draws().size() == 2 && s.waiting() == 0);
    plan(s, lights, 8);
    GIANT_CHECK(s.draws().empty());
}

GIANT_TEST("local shadows: a moved or changed light is unshadowed until drawn again") {
    LocalShadows s(16);
    std::vector<LocalLight> lights{lamp(1, {0.0, 0.0, 0.0})};
    plan(s, lights);
    lights[0].position.x = 0.5;
    plan(s, lights, 2);
    GIANT_CHECK(s.draws().size() == 2);
    GIANT_CHECK(shadowed(s, 0) != nullptr && shadowed(s, 0)->record.drawn == 0x3u); // old faces not used
    plan(s, lights, 24);
    GIANT_CHECK(s.draws().size() == 4);
    lights[0].shadow_near = 0.3f;
    plan(s, lights, 24);
    GIANT_CHECK(s.draws().size() == 6);
    GIANT_CHECK(shadowed(s, 0) != nullptr && std::fabs(shadowed(s, 0)->record.near - 0.3f) < 1e-6f);
    // Moved a little (a lantern swinging): its old faces shade meanwhile, looked up from where
    // they were drawn; drawn again all at once, whatever the budget, so that no two of them are
    // from different places.
    plan(s, lights, 24);
    GIANT_CHECK(s.draws().empty());
    lights[0].position.x += 0.2; // under 25 cm (5% of its 5 m range)
    plan(s, lights, 0);
    GIANT_CHECK(s.draws().empty() && s.waiting() == 6);
    GIANT_CHECK(shadowed(s, 0) != nullptr && shadowed(s, 0)->record.drawn == 0x3fu &&
                std::fabs(shadowed(s, 0)->record.offset[0] + 0.2f) < 1e-5f && shadowed(s, 0)->record.offset[1] == 0.0f);
    plan(s, lights, 2);
    GIANT_CHECK(s.draws().size() == 6 && s.waiting() == 0);
    GIANT_CHECK(shadowed(s, 0)->record.drawn == 0x3fu && shadowed(s, 0)->record.offset[0] == 0.0f);
    // Two moved with room for one and a half: one is drawn whole, the other waits whole.
    {
        LocalShadows two(16);
        std::vector<LocalLight> pair{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {8.0, 0.0, 0.0})};
        plan(two, pair);
        for (LocalLight& l : pair) l.position.y += 0.1;
        plan(two, pair, 9);
        GIANT_CHECK(two.draws().size() == 6 && two.waiting() == 6);
        plan(two, pair, 9);
        GIANT_CHECK(two.draws().size() == 6 && two.waiting() == 0);
    }
    // Lights with nothing drawn, which go first, do not leave it waiting for good.
    {
        LocalShadows busy(16);
        std::vector<LocalLight> all{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {8.0, 0.0, 0.0}, LightKind::spot)};
        all[1].direction = {1.0f, 0.0f, 0.0f};
        plan(busy, all);
        u32 whole = 0;
        for (u32 k = 1; k <= 90; ++k) {
            all[0].position.y = k % 2 == 0 ? 0.0 : 0.02;
            all[1].direction = normalize_or_zero(Vec3{std::cos(0.05f * float(k)), 0.0f, std::sin(0.05f * float(k))});
            plan(busy, all, 6);
            GIANT_CHECK(busy.draws().size() <= 11);
            whole += busy.draws().size() >= 6 ? 1u : 0u;
            GIANT_CHECK(shadowed(busy, 1) != nullptr); // the turning one every frame
        }
        std::printf("    a swinging lamp beside a turning spot drawn %u times in 90 frames\n", whole);
        GIANT_CHECK(whole >= 2);
    }
    // One carried fast goes before others that move a little: drawn every frame.
    {
        LocalShadows town(64);
        std::vector<LocalLight> all;
        for (u32 k = 0; k < 8; ++k) all.push_back(lamp(k + 1, {4.0 + k, 0.0, 0.0}));
        all.push_back(lamp(20, {0.0, 0.0, 30.0}));
        plan(town, all, 54);
        for (u32 k = 1; k <= 12; ++k) {
            for (u32 l = 0; l < 8; ++l) all[l].position.y = k % 2 == 0 ? 0.0 : 0.02;
            all[8].position.x += 0.1;
            plan(town, all, 12);
            GIANT_CHECK(shadowed(town, 8) != nullptr && shadowed(town, 8)->record.offset[0] == 0.0f);
        }
    }
    // Moved on further than that from where they were drawn: dropped.
    lights[0].position.x += 0.3;
    plan(s, lights, 0);
    GIANT_CHECK(shadowed(s, 0) == nullptr);
    plan(s, lights, 24);
    GIANT_CHECK(s.draws().size() == 6 && shadowed(s, 0)->record.drawn == 0x3fu);
    // A spot turned: dropped at once.
    std::vector<LocalLight> spot{lamp(5, {0.0, 3.0, 0.0}, LightKind::spot)};
    spot[0].direction = {0.0f, -1.0f, 0.0f};
    plan(s, spot, 24);
    spot[0].direction = {0.1f, -1.0f, 0.0f};
    plan(s, spot, 0);
    GIANT_CHECK(shadowed(s, 0) == nullptr);
    // A point light turned spot gives back five tiles.
    lights[0].kind = LightKind::spot;
    plan(s, lights, 24);
    GIANT_CHECK(s.draws().size() == 1 && s.tiles_used() == 2); // and the spot's
}

GIANT_TEST("local shadows: casters changing near a light draw it again, the old depths standing in") {
    LocalShadows s(16);
    std::vector<LocalLight> lights{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {100.0, 0.0, 0.0})};
    plan(s, lights);
    Boxes far;
    far.push_back({DVec3{50.0, -1.0, -1.0}, DVec3{52.0, 1.0, 1.0}});
    plan(s, lights, 24, far);
    GIANT_CHECK(s.draws().empty());
    Boxes near;
    near.push_back({DVec3{4.5, -0.1, -0.1}, DVec3{4.8, 0.1, 0.1}}); // 4.5 m from the first: inside its 5 m
    plan(s, lights, 2, near);
    // Only the face that sees it (+x, the first light's first tile).
    GIANT_CHECK(s.draws().size() == 1 && s.waiting() == 0);
    GIANT_CHECK(s.draws().size() == 1 && s.draws()[0].tile == shadowed(s, 0)->record.tile);
    GIANT_CHECK(shadowed(s, 0)->record.drawn == 0x3fu);
    // Up a corner (+x, +y, +z): three faces, two drawn now, the old depths standing in for the third.
    Boxes corner;
    corner.push_back({DVec3{2.5, 2.5, 2.5}, DVec3{2.6, 2.6, 2.6}});
    plan(s, lights, 2, corner);
    GIANT_CHECK(s.draws().size() == 2);
    GIANT_CHECK(shadowed(s, 0)->record.drawn == 0x3fu); // still shaded with the old faces
    GIANT_CHECK(s.waiting() == 1);
    plan(s, lights, 24); // the rest without being asked again
    GIANT_CHECK(s.draws().size() == 1);
    plan(s, lights, 24, {}, true);
    GIANT_CHECK(s.draws().size() == 12);
    s.invalidate_all();
    plan(s, lights, 24);
    GIANT_CHECK(s.draws().size() == 12);
}

GIANT_TEST("local shadows: a face sees a box only inside its four sides") {
    const DVec3 at{10.0, 2.0, -5.0};
    const auto sees = [&](u32 face, const DVec3& c, double h) {
        return LocalShadows::face_sees_box(LightKind::point, {}, 0.0f, face, at, at + c - DVec3{h, h, h},
                                           at + c + DVec3{h, h, h});
    };
    // Straight ahead of +x (face 0) only; a box round the light every face.
    GIANT_CHECK(sees(0, {5.0, 0.0, 0.0}, 0.5) && !sees(1, {5.0, 0.0, 0.0}, 0.5) && !sees(2, {5.0, 0.0, 0.0}, 0.5) &&
                !sees(3, {5.0, 0.0, 0.0}, 0.5) && !sees(4, {5.0, 0.0, 0.0}, 0.5) && !sees(5, {5.0, 0.0, 0.0}, 0.5));
    for (u32 f = 0; f < 6; ++f) GIANT_CHECK(sees(f, {0.0, 0.0, 0.0}, 0.5));
    // On the edge between +x and +y: both.
    GIANT_CHECK(sees(0, {4.0, 4.0, 0.0}, 0.2) && sees(2, {4.0, 4.0, 0.0}, 0.2) && !sees(1, {4.0, 4.0, 0.0}, 0.2));
    // A spot looking down sees below, not beside.
    GIANT_CHECK(LocalShadows::face_sees_box(LightKind::spot, {0.0f, -1.0f, 0.0f}, 0.5f, 0, at,
                                            at + DVec3{-0.5, -6.0, -0.5}, at + DVec3{0.5, -5.0, 0.5}));
    GIANT_CHECK(!LocalShadows::face_sees_box(LightKind::spot, {0.0f, -1.0f, 0.0f}, 0.5f, 0, at,
                                             at + DVec3{5.5, -1.0, -0.5}, at + DVec3{6.5, 0.0, 0.5}));
    // A bad box: none.
    GIANT_CHECK(!sees(0, {5.0, 0.0, 0.0}, -1.0));
}

GIANT_TEST("local shadows: a light's planes hold its reach and every face's part of it") {
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const DVec3 camera{-200.0, 10.0, 40.0};
    LocalShadows::Face f;
    f.position = camera + DVec3{12.0, 3.0, -7.0};
    f.range = 6.0f;
    f.near = 0.2f;
    float planes[20];
    LocalShadows::light_planes(f, camera, planes);
    const Vec3 l = to_camera_relative(f.position, camera);
    for (int k = 0; k < 2000; ++k) {
        const Vec3 d{u(rng), u(rng), u(rng)};
        if (length(d) > 1.0f) continue;
        const Vec3 p = l + d * f.range; // within reach
        for (u32 i = 0; i < 5; ++i) {
            GIANT_CHECK(planes[i * 4] * p.x + planes[i * 4 + 1] * p.y + planes[i * 4 + 2] * p.z + planes[i * 4 + 3] >=
                        -1e-4f);
        }
    }
    // Out of reach beside or below: outside; above: kept (the box is open there).
    const auto inside = [&](const Vec3& p) {
        for (u32 i = 0; i < 5; ++i) {
            if (planes[i * 4] * p.x + planes[i * 4 + 1] * p.y + planes[i * 4 + 2] * p.z + planes[i * 4 + 3] < 0.0f)
                return false;
        }
        return true;
    };
    GIANT_CHECK(!inside(l + Vec3{6.5f, 0.0f, 0.0f}) && !inside(l + Vec3{0.0f, 0.0f, -6.5f}) &&
                !inside(l + Vec3{0.0f, -6.5f, 0.0f}));
    GIANT_CHECK(inside(l + Vec3{0.0f, 50.0f, 0.0f}));
}

GIANT_TEST("local shadows: a light cut short by the budget stays in step: its faces drawn together after") {
    LocalShadows s(32);
    std::vector<LocalLight> lights{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {100.0, 0.0, 0.0}), lamp(3, {200.0, 0.0, 0.0})};
    plan(s, lights);
    // All three move every frame (lanterns swinging); 8 faces a frame.
    for (int f = 0; f < 30; ++f) {
        for (LocalLight& l : lights) l.position.y += 0.5;
        plan(s, lights, 8);
        GIANT_CHECK(s.draws().size() == 8);
        // At most two lights a frame: a whole one and part of the next, never three.
        u32 lights_drawn = 0;
        for (usize i = 0; i < s.draws().size(); ++i) {
            if (i == 0 || s.draws()[i].first_tile != s.draws()[i - 1].first_tile) ++lights_drawn;
        }
        GIANT_CHECK(lights_drawn <= 2);
    }
}

GIANT_TEST("local shadows: out of tiles, lights not wanted this frame give theirs up, oldest first") {
    LocalShadows s(12);
    std::vector<LocalLight> a{lamp(1, {0.0, 0.0, 0.0})};
    std::vector<LocalLight> b{lamp(2, {0.0, 0.0, 0.0})};
    std::vector<LocalLight> c{lamp(3, {0.0, 0.0, 0.0})};
    plan(s, a);
    plan(s, b);
    GIANT_CHECK(s.tiles_used() == 12);
    plan(s, c); // takes the first's (older)
    GIANT_CHECK(s.tiles_used() == 12 && s.draws().size() == 6);
    plan(s, b);
    GIANT_CHECK(s.draws().empty()); // kept its tiles
    plan(s, a);
    GIANT_CHECK(s.draws().size() == 6); // drawn again: it lost them
    // All wanted at once: the nearest (listed first) get them, the rest go unshadowed.
    std::vector<LocalLight> all{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {5.0, 0.0, 0.0}), lamp(3, {9.0, 0.0, 0.0})};
    plan(s, all, 100);
    GIANT_CHECK(s.shadowed().size() == 2);
    GIANT_CHECK(shadowed(s, 2) == nullptr);
}

GIANT_TEST("local shadows: one shadow per id, none without; unused entries forgotten in time") {
    LocalShadows s(32);
    std::vector<LocalLight> lights{lamp(4, {0.0, 0.0, 0.0}), lamp(4, {1.0, 0.0, 0.0}), lamp(0, {2.0, 0.0, 0.0})};
    plan(s, lights);
    GIANT_CHECK(s.shadowed().size() == 1 && s.shadowed()[0].light == 0);
    GIANT_CHECK(s.tiles_used() == 6);
    const std::vector<LocalLight> none;
    for (int i = 0; i < 600; ++i) plan(s, none);
    GIANT_CHECK(s.tiles_used() == 6);
    plan(s, none);
    GIANT_CHECK(s.tiles_used() == 0);
}

GIANT_TEST("local shadows: a face's matrix and planes find the texel the shader reads") {
    std::mt19937 rng(5);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const DVec3 camera{1000.0, 20.0, -300.0};
    for (int light = 0; light < 40; ++light) {
        const bool spot = light % 2 == 0;
        const LightKind kind = spot ? LightKind::spot : LightKind::point;
        const Vec3 direction{u(rng), u(rng), u(rng)};
        const float outer = 0.2f + 0.6f * (u(rng) + 1.0f);
        for (u32 face = 0; face < (spot ? 1u : 6u); ++face) {
            LocalShadows::Face f;
            f.position = camera + DVec3{u(rng) * 30.0, u(rng) * 5.0, u(rng) * 30.0};
            LocalShadows::face_axes(kind, direction, face, f.forward, f.right);
            f.tan_half = LocalShadows::tan_half(kind, outer);
            f.near = 0.2f;
            f.range = 7.0f;
            GIANT_CHECK(std::fabs(length(f.forward) - 1.0f) < 1e-4f && std::fabs(length(f.right) - 1.0f) < 1e-4f);
            GIANT_CHECK(std::fabs(dot(f.forward, f.right)) < 1e-4f);
            const Mat4 m = LocalShadows::face_matrix(f, camera);
            float planes[20];
            LocalShadows::face_planes(f, camera, planes);
            const Vec3 l = to_camera_relative(f.position, camera);
            const Vec3 up = cross(f.right, f.forward);
            for (int k = 0; k < 50; ++k) {
                // A point in front of the light, maybe outside the face.
                const float along = 0.05f + 6.0f * (u(rng) + 1.0f);
                const float sx = u(rng) * 1.3f;
                const float sy = u(rng) * 1.3f;
                const Vec3 d = f.forward * along + f.right * (sx * along * f.tan_half) + up * (sy * along * f.tan_half);
                const Vec3 p = l + d;
                const Vec4 clip = m * Vec4{p.x, p.y, p.z, 1.0f};
                GIANT_CHECK(std::fabs(clip.w - along) < 1e-3f * along + 1e-3f);
                const float nx = clip.x / clip.w;
                const float ny = clip.y / clip.w;
                const float nz = clip.z / clip.w;
                // As shaders/lights.slang: x, y across the tile, depth near / along.
                const float x = dot(d, f.right) / (along * f.tan_half);
                const float y = dot(d, up) / (along * f.tan_half);
                GIANT_CHECK(std::fabs(nx - x) < 1e-3f && std::fabs(ny - y) < 1e-3f);
                GIANT_CHECK(std::fabs(nz - f.near / along) < 1e-4f * (1.0f + nz));
                // In the face and within the light's reach (nearer than `near`: clipped by the projection).
                const bool inside = std::fabs(x) <= 1.0f && std::fabs(y) <= 1.0f && along <= f.range;
                bool in_planes = true;
                for (u32 i = 0; i < 5; ++i) {
                    const float s = planes[i * 4] * p.x + planes[i * 4 + 1] * p.y + planes[i * 4 + 2] * p.z +
                                    planes[i * 4 + 3];
                    in_planes = in_planes && s >= -1e-5f;
                }
                const float margin = std::min({std::fabs(std::fabs(x) - 1.0f), std::fabs(std::fabs(y) - 1.0f),
                                               std::fabs(along - f.range)});
                if (margin > 1e-2f) GIANT_CHECK(inside == in_planes);
            }
        }
    }
}

GIANT_TEST("local shadows: a point light's faces cover every direction, each the one its major axis picks") {
    std::mt19937 rng(11);
    std::uniform_real_distribution<float> u(-1.0f, 1.0f);
    const float t = LocalShadows::tan_half(LightKind::point, 0.0f);
    GIANT_CHECK(t > 1.0f && t < 1.05f);
    for (int k = 0; k < 2000; ++k) {
        const Vec3 d{u(rng), u(rng), u(rng)};
        const Vec3 m{std::fabs(d.x), std::fabs(d.y), std::fabs(d.z)};
        // The shader's pick (shaders/lights.slang light_shadow).
        u32 face = 0;
        if (m.x >= m.y && m.x >= m.z) face = d.x >= 0.0f ? 0u : 1u;
        else if (m.y >= m.z) face = d.y >= 0.0f ? 2u : 3u;
        else face = d.z >= 0.0f ? 4u : 5u;
        Vec3 forward;
        Vec3 right;
        LocalShadows::face_axes(LightKind::point, {}, face, forward, right);
        const float along = dot(d, forward);
        const Vec3 up = cross(right, forward);
        GIANT_CHECK(along > 0.0f);
        GIANT_CHECK(std::fabs(dot(d, right)) <= along * t && std::fabs(dot(d, up)) <= along * t);
    }
}

GIANT_TEST("local shadows: lights changing every frame share the budget, every face coming round") {
    LocalShadows s(32);
    std::vector<LocalLight> lights{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {20.0, 0.0, 0.0})};
    plan(s, lights, 24);
    const Boxes both{{DVec3{-1.0, -1.0, -1.0}, DVec3{21.0, 1.0, 1.0}}}; // something moving by both, every frame
    std::vector<u32> times(12, 0);
    for (int frame = 0; frame < 12; ++frame) {
        plan(s, lights, 4, both);
        GIANT_CHECK(s.draws().size() == 4);
        for (const LocalShadows::Face& f : s.draws()) {
            const u32 base0 = shadowed(s, 0)->record.tile;
            const u32 base1 = shadowed(s, 1)->record.tile;
            const u32 k = f.tile >= base0 && f.tile < base0 + 24 ? (f.tile - base0) / 4 : 6 + (f.tile - base1) / 4;
            if (k < 12) ++times[k];
        }
        GIANT_CHECK(shadowed(s, 0)->record.drawn == 0x3fu && shadowed(s, 1)->record.drawn == 0x3fu);
    }
    // 48 faces drawn over 12 frames: each of the 12 four times.
    for (const u32 t : times) GIANT_CHECK(t == 4);
    // A swinging light (always moving a little): all six of its faces come round.
    std::vector<LocalLight> swing{lamp(3, {0.0, 5.0, 0.0})};
    u32 seen = 0;
    for (int frame = 0; frame < 4; ++frame) {
        swing[0].position.x = 0.01 * (frame % 2);
        plan(s, swing, frame == 0 ? 24 : 2);
        for (const LocalShadows::Face& f : s.draws()) seen |= 1u << ((f.tile - shadowed(s, 0)->record.tile) / 4);
        GIANT_CHECK(shadowed(s, 0)->record.drawn == 0x3fu);
    }
    GIANT_CHECK(seen == 0x3fu);
    // Lights moving fast (past where old faces are kept, every frame):
    // their faces still all come round, both lights'.
    LocalShadows fast(32);
    std::vector<LocalLight> runners{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {20.0, 0.0, 0.0})};
    u32 got[2] = {0, 0};
    for (int frame = 0; frame < 12; ++frame) {
        runners[0].position.x += 0.1;
        runners[1].position.x += 0.1;
        plan(fast, runners, 4);
        for (const LocalShadows::Face& f : fast.draws()) {
            for (u32 l = 0; l < 2; ++l) {
                const LocalShadows::Shadowed* sh = shadowed(fast, l);
                if (sh != nullptr && f.tile >= sh->record.tile && f.tile < sh->record.tile + 24u)
                    got[l] |= 1u << ((f.tile - sh->record.tile) / 4);
            }
        }
    }
    GIANT_CHECK(got[0] == 0x3fu && got[1] == 0x3fu);
}

GIANT_TEST("local shadows: casters changing near a light out of view draw it again when back") {
    LocalShadows s(16);
    std::vector<LocalLight> lights{lamp(1, {0.0, 0.0, 0.0})};
    plan(s, lights);
    const std::vector<LocalLight> none;
    const Boxes at{{DVec3{4.5, -0.1, -0.1}, DVec3{4.8, 0.1, 0.1}}}; // (grown 2 m for swaying: still +x's alone)
    plan(s, none, 24, at);
    GIANT_CHECK(s.draws().empty());
    plan(s, none);
    plan(s, lights);
    GIANT_CHECK(s.draws().size() == 1); // the face that sees it (+x)
}

GIANT_TEST("local shadows: faces that could not be drawn are drawn again, unshadowed meanwhile") {
    LocalShadows s(16);
    std::vector<LocalLight> lights{lamp(1, {0.0, 0.0, 0.0})};
    plan(s, lights, 4);
    s.undo_draws(2); // the first two drawn, the rest not
    GIANT_CHECK(s.draws().size() == 2);
    plan(s, lights, 24);
    GIANT_CHECK(s.draws().size() == 4 && shadowed(s, 0)->record.drawn == 0x3fu);
    s.invalidate_all();
    plan(s, lights, 4);
    s.undo_draws();
    GIANT_CHECK(s.draws().empty());
    plan(s, lights, 24);
    GIANT_CHECK(s.draws().size() == 6 && shadowed(s, 0)->record.drawn == 0x3fu);
}

GIANT_TEST("local shadows: a spot keeps the right axis and axis it was drawn with, also when the right axis jumps") {
    LocalShadows s(16);
    std::vector<LocalLight> spot{lamp(1, {0.0, 3.0, 0.0}, LightKind::spot)};
    // Its axis just under 0.9 along x: the right axis is made from x.
    spot[0].direction = normalize_or_zero(Vec3{0.8999f, -std::sqrt(1.0f - 0.8999f * 0.8999f), 0.0f});
    plan(s, spot);
    const Vec3 drawn{shadowed(s, 0)->record.right[0], shadowed(s, 0)->record.right[1], shadowed(s, 0)->record.right[2]};
    // Turned a hair: kept (and its record's right axis is still the drawn one) while drawn again.
    spot[0].direction = normalize_or_zero(Vec3{0.89995f, -std::sqrt(1.0f - 0.89995f * 0.89995f), 0.00001f});
    plan(s, spot, 0);
    GIANT_CHECK(shadowed(s, 0) != nullptr);
    if (shadowed(s, 0) != nullptr) {
        const LightShadowRight r{shadowed(s, 0)->record.right};
        GIANT_CHECK(r.v.x == drawn.x && r.v.y == drawn.y && r.v.z == drawn.z);
    }
    // Over 0.9: made from z now, a quarter turn from before: still looked up as it was drawn.
    spot[0].direction = normalize_or_zero(Vec3{0.9001f, -std::sqrt(1.0f - 0.9001f * 0.9001f), 0.0f});
    plan(s, spot, 0);
    GIANT_CHECK(shadowed(s, 0) != nullptr);
    if (shadowed(s, 0) != nullptr) {
        const LightShadowRight r{shadowed(s, 0)->record.right};
        GIANT_CHECK(r.v.x == drawn.x && r.v.y == drawn.y && r.v.z == drawn.z);
        GIANT_CHECK(std::fabs(shadowed(s, 0)->record.forward[0] - 0.8999f) < 1e-4f);
    }
    plan(s, spot);
    const LightShadowRight now{shadowed(s, 0)->record.right};
    GIANT_CHECK(std::fabs(now.v.x * drawn.x + now.v.y * drawn.y + now.v.z * drawn.z) < 0.1f);
}

GIANT_TEST("local shadows: a light far from the camera takes small tiles, a quarter the room; near again, large") {
    LocalShadows s(16); // 64 quarter tiles
    small_from_six(s);
    std::vector<LocalLight> lights{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {100.0, 0.0, 0.0})}; // (range 5 m)
    const auto run = [&](const DVec3& camera, u32 budget = 24) {
        s.plan(candidates(lights), camera, {}, false, budget);
    };
    // The camera by the first: it is large (24 quarters), the other 20 ranges off small (6).
    run({1.0, 0.0, 0.0});
    const LocalShadows::Shadowed* a = shadowed(s, 0);
    const LocalShadows::Shadowed* b = shadowed(s, 1);
    GIANT_CHECK(a != nullptr && b != nullptr && s.draws().size() == 12);
    if (a == nullptr || b == nullptr) return;
    GIANT_CHECK(a->record.size == 256 && b->record.size == 128 && a->record.drawn == 0x3fu && b->record.drawn == 0x3fu);
    GIANT_CHECK(s.tiles_used() == 8); // (30 quarters)
    // Its faces follow one another, each a quarter tile, drawn at its size; the guard band is as many texels.
    for (u32 f = 0; f < 6; ++f) {
        const LocalShadows::Face& face = s.draws()[6 + f];
        GIANT_CHECK(face.tile == b->record.tile + f && face.size == 128);
        GIANT_CHECK(std::abs(face.tan_half - (1.0f + 4.0f / 128.0f)) < 1e-6f && face.tan_half == b->record.tan_half);
    }
    GIANT_CHECK(std::abs(a->record.tan_half - (1.0f + 4.0f / 256.0f)) < 1e-6f);
    // Nothing changes while the camera stays, or moves a little about the line (6 ranges: 30 m):
    // from 31 m off the first keeps its large tiles, and the second, 25 m off, its small ones.
    run({1.0, 0.0, 0.0});
    GIANT_CHECK(s.draws().empty());
    lights[1].position = {32.0, 0.0, 0.0};
    run({1.0, 0.0, 0.0}); // (moved: drawn again, its small tiles kept: 31 m off)
    GIANT_CHECK(shadowed(s, 1) != nullptr && shadowed(s, 1)->record.size == 128);
    run({7.0, 0.0, 0.0}); // (25 m off: still small, over three quarters of the line)
    GIANT_CHECK(s.draws().empty() && shadowed(s, 1)->record.size == 128);
    // Well inside the line: large tiles, drawn at once (unshadowed only if the budget ran out).
    run({20.0, 0.0, 0.0});
    GIANT_CHECK(shadowed(s, 1) != nullptr && shadowed(s, 1)->record.size == 256 && shadowed(s, 1)->record.drawn == 0x3fu);
    GIANT_CHECK(shadowed(s, 0)->record.size == 256 && s.draws().size() == 6); // (the first, 20 m off, keeps its own)
    GIANT_CHECK(s.tiles_used() == 12);
    // Far from both: both small, in the room the large ones had.
    run({20.0, 400.0, 0.0});
    GIANT_CHECK(shadowed(s, 0)->record.size == 128 && shadowed(s, 1)->record.size == 128 && s.tiles_used() == 3);
    // Large tiles are handed out from the bottom of the atlas and small ones from the top, so
    // small ones do not split the room large ones need.
    LocalShadows two(16);
    small_from_six(two);
    std::vector<LocalLight> pair{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {100.0, 0.0, 0.0})};
    two.plan(candidates(pair), DVec3{}, {}, false, 24);
    GIANT_CHECK(shadowed(two, 0)->record.tile == 0 && shadowed(two, 1)->record.tile == 64 - 6);
    // More near lights than the atlas holds large: the furthest take small tiles (here all of
    // them: the room is too small to keep one large), so each has a shadow.
    LocalShadows full(8); // 32 quarters
    small_from_six(full);
    std::vector<LocalLight> three{lamp(1, {0.0, 0.0, 0.0}), lamp(2, {3.0, 0.0, 0.0}), lamp(3, {6.0, 0.0, 0.0})};
    full.plan(candidates(three), DVec3{}, {}, false, 24);
    for (u32 i = 0; i < 3; ++i) GIANT_CHECK(shadowed(full, i) != nullptr && shadowed(full, i)->record.size == 128);
    GIANT_CHECK(full.small() == 3 && full.no_room() == 0 && full.tiles_used() == 5);
    full.plan(candidates(three), DVec3{}, {}, false, 24);
    GIANT_CHECK(full.draws().empty());
    // Never small with the setting at 0.
    LocalShadows never(16);
    small_from_six(never);
    never.small_texels = 0.0f;
    never.plan(candidates(pair), DVec3{}, {}, false, 24);
    GIANT_CHECK(shadowed(never, 1) != nullptr && shadowed(never, 1)->record.size == 256 && never.small() == 0);
}

GIANT_TEST("local shadows: a change of size keeps the old tiles' shadow until the new are drawn") {
    LocalShadows s(16);
    small_from_six(s);
    std::vector<LocalLight> lights{lamp(1, {100.0, 0.0, 0.0})};
    s.plan(candidates(lights), DVec3{}, {}, false, 24);
    GIANT_CHECK(shadowed(s, 0) != nullptr && shadowed(s, 0)->record.size == 128 && s.tiles_used() == 2);
    const u32 old = shadowed(s, 0)->record.tile;
    // The camera comes near, two faces a frame: the small tiles shade until all six large are in.
    const DVec3 by{99.0, 0.0, 0.0};
    for (int frame = 0; frame < 2; ++frame) {
        s.plan(candidates(lights), by, {}, false, 2);
        GIANT_CHECK(s.draws().size() == 2 && s.draws()[0].size == 256);
        const LocalShadows::Shadowed* x = shadowed(s, 0);
        GIANT_CHECK(x != nullptr && x->record.size == 128 && x->record.tile == old && x->record.drawn == 0x3fu);
        GIANT_CHECK(s.tiles_used() == 8); // (6 + 24 quarters)
    }
    s.undo_draws(1); // (one of them could not be drawn: it is drawn again, the old still standing in)
    s.plan(candidates(lights), by, {}, false, 2);
    GIANT_CHECK(shadowed(s, 0)->record.size == 128 && s.draws().size() == 2);
    s.plan(candidates(lights), by, {}, false, 2);
    const LocalShadows::Shadowed* x = shadowed(s, 0);
    GIANT_CHECK(x != nullptr && x->record.size == 256 && x->record.drawn == 0x3fu && s.tiles_used() == 6);
    s.plan(candidates(lights), by, {}, false, 2);
    GIANT_CHECK(s.draws().empty() && s.waiting() == 0);
    // Its range alone changing draws it again with what was drawn standing in; its near
    // distance leaves it unshadowed until drawn.
    lights[0].range = 5.5f;
    s.plan(candidates(lights), by, {}, false, 2);
    GIANT_CHECK(shadowed(s, 0) != nullptr && shadowed(s, 0)->record.drawn == 0x3fu && s.waiting() == 4);
    lights[0].shadow_near = 0.5f;
    s.plan(candidates(lights), by, {}, false, 2);
    GIANT_CHECK(shadowed(s, 0) != nullptr && std::popcount(shadowed(s, 0)->record.drawn) == 2);
}

GIANT_TEST("local shadows: a full atlas: the light by the camera takes room from the furthest, once") {
    LocalShadows s(32); // 128 quarters: 21 far point lights fill it (126)
    small_from_six(s);
    std::vector<LocalLight> lights;
    for (u32 i = 0; i < 21; ++i) lights.push_back(lamp(1 + i, {100.0 + 40.0 * i, 0.0, 0.0}));
    s.plan(candidates(lights), DVec3{}, {}, false, 384);
    GIANT_CHECK(s.shadowed().size() == 21 && s.small() == 21 && s.no_room() == 0 && s.tiles_used() == 32);
    // The camera goes to the first: it gets large tiles (its small ones shading meanwhile),
    // the furthest lights give up theirs, and the ones between keep theirs.
    const DVec3 by{99.0, 0.0, 0.0};
    s.plan(candidates(lights), by, {}, false, 384);
    GIANT_CHECK(shadowed(s, 0) != nullptr && shadowed(s, 0)->record.drawn == 0x3fu);
    s.plan(candidates(lights), by, {}, false, 384);
    GIANT_CHECK(shadowed(s, 0) != nullptr && shadowed(s, 0)->record.size == 256 && shadowed(s, 0)->record.tile == 0);
    for (int frame = 0; frame < 3; ++frame) s.plan(candidates(lights), by, {}, false, 384);
    GIANT_CHECK(s.draws().empty() && s.no_room() == 3 && s.shadowed().size() == 18 && s.small() == 17);
    for (u32 i = 0; i < 18; ++i) GIANT_CHECK(shadowed(s, i) != nullptr && shadowed(s, i)->record.drawn == 0x3fu);
    for (u32 i = 18; i < 21; ++i) GIANT_CHECK(shadowed(s, i) == nullptr);
}

GIANT_TEST("local shadows: undoing a small face's draw marks that face") {
    LocalShadows s(4);
    small_from_six(s);
    std::vector<LocalLight> lights{lamp(1, {100.0, 0.0, 0.0})};
    s.plan(candidates(lights), DVec3{}, {}, false, 24);
    GIANT_CHECK(s.draws().size() == 6 && s.draws()[3].size == 128);
    s.undo_draws(3); // faces 3, 4, 5 were not drawn
    s.plan(candidates(lights), DVec3{}, {}, false, 24);
    GIANT_CHECK(s.draws().size() == 3 && s.draws()[0].tile == shadowed(s, 0)->record.tile + 3u);
}

GIANT_TEST("local shadows: a light hidden behind a wall keeps its tiles before one out of view, and is not forgotten") {
    LocalShadows s(12);
    const std::vector<LocalLight> a{lamp(1, {0.0, 0.0, 0.0})};
    const std::vector<LocalLight> b{lamp(2, {0.0, 0.0, 0.0})};
    const std::vector<LocalLight> c{lamp(3, {0.0, 0.0, 0.0})};
    const std::vector<LocalLight> none;
    const std::vector<u32> hidden_a{1};
    plan(s, a);
    plan(s, b);
    GIANT_CHECK(s.tiles_used() == 12);
    // The first is in the view but hidden, the second out of it: a third takes the second's
    // tiles though they are newer.
    s.plan(candidates(c), DVec3{}, {}, false, 24, hidden_a);
    GIANT_CHECK(s.draws().size() == 6);
    plan(s, a);
    GIANT_CHECK(s.draws().empty()); // the hidden one kept its tiles: shadowed at once when seen
    plan(s, b);
    GIANT_CHECK(s.draws().size() == 6);
    // Hidden for longer than an unused entry is kept: still not forgotten.
    LocalShadows t(32);
    plan(t, a);
    for (int i = 0; i < 700; ++i) t.plan(candidates(none), DVec3{}, {}, false, 24, hidden_a);
    GIANT_CHECK(t.tiles_used() == 6);
    plan(t, a);
    GIANT_CHECK(t.draws().empty());
    for (int i = 0; i < 602; ++i) plan(t, none);
    GIANT_CHECK(t.tiles_used() == 0);
}

GIANT_TEST("local shadows: a lamp's lit box comes from its drawn faces, grows where casters change, tightens when drawn again") {
    LocalShadows s(64);
    std::vector<LocalLight> lights = {lamp(5, {10.0, 2.0, -3.0})};
    lights[0].range = 8.0f;
    lights[0].shadow_near = 0.1f;
    plan(s, lights);
    const std::vector<LocalShadows::Face> faces = s.draws();
    GIANT_CHECK(faces.size() == 6);
    const u64 drawn = s.frame();
    // A room round the lamp: 3 m each way across, 1.5 m down to the floor, 0.5 m up to the ceiling.
    std::vector<float> boxes;
    for (usize i = 0; i < faces.size(); ++i) {
        GIANT_CHECK(faces[i].id == 5 && faces[i].face == i && faces[i].count == 6);
        boxes.insert(boxes.end(), {-3.0f, -1.5f, -3.0f, 3.0f, 0.5f, 3.0f});
    }
    DVec3 lo, hi;
    GIANT_CHECK(!s.bound(lights[0], lo, hi)); // nothing read yet
    s.read_bounds(drawn, std::span(faces).first(5), boxes);
    GIANT_CHECK(!s.bound(lights[0], lo, hi)); // a face still to come
    s.read_bounds(drawn, std::span(faces).subspan(5), std::span(boxes).subspan(30));
    GIANT_CHECK(s.bound(lights[0], lo, hi));
    std::printf("    lit box: %.2f %.2f %.2f to %.2f %.2f %.2f\n", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
    // The room, a few centimetres more (a texel and a half, rounding), never the sphere's 8 m.
    GIANT_CHECK(lo.y < 0.5 && lo.y > 0.3 && hi.y > 2.5 && hi.y < 2.7);
    GIANT_CHECK(lo.x < 7.0 && lo.x > 6.8 && hi.x > 13.0 && hi.x < 13.2);
    // Not for the lamp moved, or its range changed (drawn again first).
    LocalLight moved = lights[0];
    moved.position.x += 0.01;
    GIANT_CHECK(!s.bound(moved, lo, hi));
    moved = lights[0];
    moved.range = 9.0f;
    GIANT_CHECK(!s.bound(moved, lo, hi));
    // A cupboard beside it moved (it may have shadowed the space behind it): the box grows out
    // that way to the lamp's reach, and only that way.
    const Boxes cupboard = {{{14.0, 1.0, -4.0}, {14.5, 3.0, -2.0}}};
    s.note_changes(cupboard, false);
    GIANT_CHECK(s.bound(lights[0], lo, hi));
    std::printf("    after a change: %.2f %.2f %.2f to %.2f %.2f %.2f\n", lo.x, lo.y, lo.z, hi.x, hi.y, hi.z);
    GIANT_CHECK(hi.x >= 18.0 - 1e-3 && lo.x > 6.8);
    // The faces that see it drawn and read again: back to the room.
    plan(s, lights, 24, cupboard);
    const std::vector<LocalShadows::Face> again = s.draws();
    GIANT_CHECK(!again.empty());
    s.read_bounds(s.frame(), again, boxes);
    GIANT_CHECK(s.bound(lights[0], lo, hi) && hi.x < 13.2);
    // An older reading arriving late does not undo a newer one.
    std::vector<float> wide(boxes.size());
    for (usize i = 0; i < wide.size(); ++i) wide[i] = boxes[i] * 2.0f;
    s.read_bounds(drawn, faces, wide);
    GIANT_CHECK(s.bound(lights[0], lo, hi) && hi.x < 13.2);
    // A reading on its way while a change came: it gets the change on arrival.
    plan(s, lights, 24, cupboard);
    const std::vector<LocalShadows::Face> late = s.draws();
    const u64 late_plan = s.frame();
    s.note_changes(cupboard, false);
    s.forget_bounds();
    s.read_bounds(late_plan, late, boxes); // (drawn before everything was forgotten: refused)
    GIANT_CHECK(!s.bound(lights[0], lo, hi));
    plan(s, lights, 24, {}, true); // (all drawn again)
    const std::vector<LocalShadows::Face> all_faces = s.draws();
    GIANT_CHECK(all_faces.size() == 6);
    const u64 all_plan = s.frame();
    s.note_changes(cupboard, false); // (after that plan drew, before its reading is in)
    s.read_bounds(all_plan, all_faces, boxes);
    GIANT_CHECK(s.bound(lights[0], lo, hi) && hi.x >= 18.0 - 1e-3);
    plan(s, lights, 24, cupboard);
    s.read_bounds(s.frame(), s.draws(), boxes);
    GIANT_CHECK(s.bound(lights[0], lo, hi) && hi.x < 13.2);
    // A change far from it: nothing. A change of everything: none known.
    s.note_changes(Boxes{{{100.0, 0.0, 0.0}, {101.0, 1.0, 1.0}}}, false);
    GIANT_CHECK(s.bound(lights[0], lo, hi) && hi.x < 13.2);
    s.invalidate_all(false); // (changes noted all along: kept)
    GIANT_CHECK(s.bound(lights[0], lo, hi));
    s.note_changes(Boxes{}, true);
    GIANT_CHECK(!s.bound(lights[0], lo, hi));
    plan(s, lights);
    s.read_bounds(s.frame(), s.draws(), boxes);
    GIANT_CHECK(s.bound(lights[0], lo, hi));
    s.invalidate_all();
    GIANT_CHECK(!s.bound(lights[0], lo, hi));
    // Far lamp groups' ids are not kept.
    std::vector<LocalShadows::Face> group = all_faces;
    for (LocalShadows::Face& f : group) f.id |= 0x80000000u;
    s.read_bounds(s.frame() + 1, group, boxes);
    GIANT_CHECK(s.bounds_known() == 0);
    // Broken readings are not used.
    plan(s, lights);
    std::vector<float> bad = boxes;
    bad[3] = std::nanf("");
    s.read_bounds(s.frame(), s.draws(), bad);
    GIANT_CHECK(!s.bound(lights[0], lo, hi));
    // A spot: its one face.
    std::vector<LocalLight> spot = {lamp(9, {0.0, 3.0, 0.0}, LightKind::spot)};
    spot[0].direction = {0.0f, -1.0f, 0.0f};
    plan(s, spot);
    GIANT_CHECK(s.draws().size() == 1);
    s.read_bounds(s.frame(), s.draws(), std::vector<float>{-1.0f, -3.0f, -1.0f, 1.0f, 0.0f, 1.0f});
    GIANT_CHECK(s.bound(spot[0], lo, hi) && lo.y > -0.2 && hi.y < 3.2);
}

GIANT_TEST("local shadows: lamps without tiles are measured for their lit boxes alone, on tiles past the atlas's") {
    LocalShadows s(16);
    // Two lamps casting no shadows (room ids), one casting.
    std::vector<LocalLight> lights = {lamp(0, {1.0, 2.0, 0.0}), lamp(0, {9.0, 2.0, 0.0}, LightKind::spot), lamp(7, {5.0, 2.0, 0.0})};
    lights[0].room_id = 11;
    lights[1].room_id = 12;
    lights[1].direction = {0.0f, -1.0f, 0.0f};
    GIANT_CHECK(LocalShadows::box_key(lights[0]) == 11 && LocalShadows::box_key(lights[2]) == 7);
    plan(s, lights);
    const usize shadow_faces = s.draws().size();
    GIANT_CHECK(shadow_faces == 6); // (the casting lamp's)
    s.measure(candidates(lights));
    const std::vector<LocalShadows::Face> faces = s.draws();
    GIANT_CHECK(faces.size() == shadow_faces + 7 && s.measured() == 7); // a point lamp's 6, a spot's 1
    for (usize i = shadow_faces; i < faces.size(); ++i) {
        const LocalShadows::Face& f = faces[i];
        GIANT_CHECK(f.tile == 16 * 4 + (i - shadow_faces)); // past the shadow tiles, a quarter each
        GIANT_CHECK(f.size == k_local_shadow_small);
        GIANT_CHECK(f.id == (i - shadow_faces < 6 ? 11u : 12u));
    }
    GIANT_CHECK(faces[shadow_faces].first_tile == faces[shadow_faces + 5].first_tile); // (one culling a lamp)
    // A lamp casting none is measured from 30 cm out (its own shade or fitting left out), a casting one
    // from its shadow's near distance.
    GIANT_CHECK(std::fabs(faces[shadow_faces].near - 0.3f) < 1e-6f && std::fabs(faces[0].near - 0.1f) < 1e-6f);
    GIANT_CHECK(faces[shadow_faces + 6].first_tile != faces[shadow_faces].first_tile);
    // They shade nothing: no shadow records for them.
    GIANT_CHECK(s.shadowed().size() == 1 && s.shadowed()[0].light == 2);
    // Read back: the lamps without shadows have lit boxes, as a casting one does.
    std::vector<float> boxes;
    for (usize i = 0; i < faces.size(); ++i) boxes.insert(boxes.end(), {-2.0f, -1.5f, -2.0f, 2.0f, 0.5f, 2.0f});
    s.read_bounds(s.frame(), faces, boxes);
    DVec3 lo, hi;
    GIANT_CHECK(s.bound(lights[0], lo, hi) && hi.x < 3.2 && lo.x > -1.2);
    GIANT_CHECK(s.bound(lights[1], lo, hi));
    GIANT_CHECK(s.bound(lights[2], lo, hi));
    // Known: not measured again.
    plan(s, lights);
    s.measure(candidates(lights));
    GIANT_CHECK(s.measured() == 0);
    // A change near one: grown, then the faces that see it measured again (once its last
    // reading is due), and tight again when read.
    const Boxes chair = {{{5.5, 1.0, -0.5}, {5.9, 2.5, 0.5}}}; // (2 m of sway margin round it)
    s.note_changes(chair, false);
    GIANT_CHECK(s.bound(lights[0], lo, hi) && hi.x > 5.0);
    u32 again = 0;
    std::vector<LocalShadows::Face> remeasured;
    for (int k = 0; k < 10 && again == 0; ++k) {
        plan(s, lights, 24, chair);
        s.measure(candidates(lights));
        again = s.measured();
        remeasured.assign(s.draws().begin() + static_cast<std::ptrdiff_t>(s.draws().size() - again), s.draws().end());
    }
    const auto of_first = std::count_if(remeasured.begin(), remeasured.end(), [](const LocalShadows::Face& f) { return f.id == 11; });
    std::printf("    faces measured again after a change: %u (%d the near lamp's)\n", again, int(of_first));
    GIANT_CHECK(of_first >= 1 && of_first < 6); // (the faces that see it, not all six; the spot's too: in its reach)
    s.read_bounds(s.frame(), remeasured, boxes);
    GIANT_CHECK(s.bound(lights[0], lo, hi) && hi.x < 3.2);
    // The budget: no more faces than it allows, a lamp's faces whole (a spot fits where a point does not).
    LocalShadows t(16);
    std::vector<LocalLight> many;
    for (u32 i = 0; i < 10; ++i) {
        many.push_back(lamp(0, {double(i) * 3.0, 2.0, 0.0}, i == 4 ? LightKind::spot : LightKind::point));
        many.back().room_id = 100 + i;
    }
    plan(t, many);
    t.measure(candidates(many));
    GIANT_CHECK(t.measured() == 24 && t.draws().back().id == 103); // four points: the rest wait
    plan(t, many);
    t.measure(candidates(many));
    // (Those measured wait for their readings.) The spot, three points (19), and no point more fits.
    GIANT_CHECK(t.measured() == 19 && t.draws().front().id == 104 && t.draws().back().id == 107);
    // Without a room id or a shadow id: lights through walls, never measured.
    LocalShadows u(16);
    std::vector<LocalLight> bare = {lamp(0, {0.0, 2.0, 0.0})};
    plan(u, bare);
    u.measure(candidates(bare));
    GIANT_CHECK(u.measured() == 0 && u.draws().empty());
    // A casting lamp with no tile to be had is measured alone too.
    LocalShadows full(1); // (room for no point lamp's six)
    std::vector<LocalLight> casting = {lamp(3, {0.0, 2.0, 0.0})};
    plan(full, casting);
    GIANT_CHECK(full.no_room() == 1);
    full.measure(candidates(casting));
    GIANT_CHECK(full.measured() == 6 && full.draws().front().tile == 4 && full.draws().front().id == 3);
}

GIANT_TEST("local shadows: a lamp moving every time it is measured is measured less and less often") {
    LocalShadows s(16);
    std::vector<LocalLight> lights = {lamp(0, {0.0, 2.0, 0.0})};
    lights[0].room_id = 21;
    std::vector<u64> when;
    for (int frame = 0; frame < 600; ++frame) {
        lights[0].position.x = 0.1 * std::sin(frame * 0.1); // a lantern swinging
        plan(s, lights);
        s.measure(candidates(lights));
        if (s.measured() != 0) when.push_back(s.frame());
        s.read_bounds(s.frame(), s.draws(), std::vector<float>(s.draws().size() * 6, 1.0f)); // (its readings never fit)
    }
    std::printf("    a swinging lamp measured %zu times in 600 frames\n", when.size());
    GIANT_CHECK(when.size() >= 3 && when.size() <= 12);
    GIANT_CHECK(when.back() - when[when.size() - 2] >= 128);
}
