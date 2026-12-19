// The sun's shadow pages on their own (src/shadow_pages.h): windows, page
// requests, the pool, what gets dirtied and what gets drawn first.
#include "giant/geometry/clusters.h"
#include "giant/geometry/mesh.h"
#include "giant_test.h"
#include "gpu_layout.h"
#include "shadow_pages.h"

#include <cmath>
#include <limits>
#include <vector>

using namespace giant;
using namespace giant::render;

namespace {

const Vec3 k_up_sun{0.0f, 1.0f, 0.0f};

struct Requests {
    std::vector<u32> bits;
    explicit Requests(const ShadowPages& s) : bits(s.levels() * (ShadowPages::k_slots / 32), 0u) {}
    // Asks for the page holding a world position on a level.
    void ask(const ShadowPages& s, u32 level, const DVec3& world) {
        const DVec3 l = s.to_light(world);
        const double size = s.page_size(level);
        const u32 slot = s.slot_of(i32(std::floor(l.x / size)), i32(std::floor(l.y / size)));
        bits[level * 8 + slot / 32] |= 1u << (slot % 32);
    }
};

bool has(u32 entry, u32 bit) { return entry != ShadowPages::k_no_page && (entry & bit) != 0u; }

} // namespace

GIANT_TEST("shadow pages: the light basis is orthonormal and looks away from the sun") {
    const Vec3 suns[] = {{0.0f, 1.0f, 0.0f}, {0.3f, 0.8f, -0.52f}, {1.0f, 0.0f, 0.0f}, {0.0f, -1.0f, 0.0f}};
    for (const Vec3& sun : suns) {
        const ShadowPages::Basis b = ShadowPages::basis_for(sun);
        GIANT_CHECK_NEAR(length(b.x), 1.0, 1e-9);
        GIANT_CHECK_NEAR(length(b.y), 1.0, 1e-9);
        GIANT_CHECK_NEAR(length(b.z), 1.0, 1e-9);
        GIANT_CHECK_NEAR(dot(b.x, b.y), 0.0, 1e-9);
        GIANT_CHECK_NEAR(dot(b.x, b.z), 0.0, 1e-9);
        GIANT_CHECK_NEAR(dot(b.y, b.z), 0.0, 1e-9);
        const DVec3 s = normalize_or_zero(DVec3{sun.x, sun.y, sun.z});
        GIANT_CHECK_NEAR(dot(b.z, s), -1.0, 1e-6);
    }
    // No direction at all: straight down, still a basis.
    const ShadowPages::Basis none = ShadowPages::basis_for(Vec3{});
    GIANT_CHECK_NEAR(none.z.y, -1.0, 1e-9);
    GIANT_CHECK_NEAR(length(none.x), 1.0, 1e-9);
}

GIANT_TEST("shadow pages: the light view is turned so walls and posts never run along the texel rows") {
    // Box edges along world x, y or z a few degrees off a texel axis are
    // stored as long staircases; the view keeps each at least 15 degrees off.
    const Vec3 suns[] = {{0.94f, 0.34f, 0.0f}, {0.0f, 0.5f, 0.87f}, {0.6f, 0.6f, 0.53f}, {-0.97f, 0.24f, 0.05f},
                         {0.3f, 0.8f, -0.52f}, {0.0f, 1.0f, 0.0f}, {0.02f, 0.2f, -0.98f}};
    const DVec3 axes[] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    for (const Vec3& sun : suns) {
        const ShadowPages::Basis b = ShadowPages::basis_for(sun);
        for (const DVec3& a : axes) {
            const double ax = dot(a, b.x), ay = dot(a, b.y);
            if (ax * ax + ay * ay < 0.05) continue; // along the light: no long edge
            const double deg = std::atan2(std::fabs(ay), std::fabs(ax)) * 57.29577951308232;
            GIANT_CHECK(std::min(deg, 90.0 - deg) > 14.5);
        }
    }
}

GIANT_TEST("shadow pages: through a day the turned view keeps its turn, swinging only now and then") {
    const DVec3 axes[] = {{1.0, 0.0, 0.0}, {0.0, 1.0, 0.0}, {0.0, 0.0, 1.0}};
    int swings = 0, steps = 0;
    for (const double tilt : {0.0, 0.3, 0.7}) { // the sun's path leaning off the town's grid
        ShadowPages::Basis was{};
        bool have = false;
        for (double a = 0.05; a < 3.09; a += 0.25 / 57.29577951308232, ++steps) { // quarter-degree sun steps
            const Vec3 sun{float(std::cos(a) * std::cos(tilt)), float(std::sin(a)), float(std::cos(a) * std::sin(tilt))};
            const ShadowPages::Basis b = ShadowPages::basis_for(sun, have ? &was : nullptr);
            for (const DVec3& axis : axes) {
                const double ax = dot(axis, b.x), ay = dot(axis, b.y);
                if (ax * ax + ay * ay < 0.05) continue;
                const double deg = std::atan2(std::fabs(ay), std::fabs(ax)) * 57.29577951308232;
                GIANT_CHECK(std::min(deg, 90.0 - deg) > 9.5);
            }
            if (have && dot(b.x, was.x) < std::cos(2.0 / 57.29577951308232)) ++swings;
            was = b;
            have = true;
        }
    }
    GIANT_CHECK(swings * 50 < steps); // a big turn on fewer than 1 step in 50
}

GIANT_TEST("shadow pages: sizes double per level and the pool is a square atlas") {
    ShadowPages s;
    GIANT_CHECK(s.levels() == 12);
    GIANT_CHECK_NEAR(s.page_size(0), 1.0, 1e-12);
    GIANT_CHECK_NEAR(s.page_size(11), 2048.0, 1e-9);
    GIANT_CHECK_NEAR(s.texel_size(0), 1.0 / 128.0, 1e-12);
    GIANT_CHECK(s.atlas_pages_per_axis() == 32);
    ShadowDesc odd;
    odd.pool_pages = 1000;
    odd.levels = 40;
    ShadowPages t(odd);
    GIANT_CHECK(t.atlas_pages_per_axis() == 32);
    GIANT_CHECK(t.levels() == 16);
    GIANT_CHECK(t.stats().capacity == 1000);
}

GIANT_TEST("shadow pages: a page asked for gets room, is drawn once, then stays") {
    ShadowPages s;
    const DVec3 camera{100.0, 5.0, -40.0};
    s.begin_frame(camera, k_up_sun);
    const DVec3 spot = camera + DVec3{0.5, -5.0, 0.5};
    GIANT_CHECK(s.entry_at(0, spot) == ShadowPages::k_no_page); // never asked for
    Requests r(s);
    r.ask(s, 0, spot);
    r.ask(s, 3, spot);
    s.request(r.bits);
    GIANT_CHECK(s.stats().resident == 2);
    const u32 waiting = s.entry_at(0, spot);
    GIANT_CHECK(waiting != ShadowPages::k_no_page);
    GIANT_CHECK(!has(waiting, ShadowPages::k_drawn_bit)); // reads as missing until drawn

    const std::vector<ShadowPages::Draw> draws = s.plan(16);
    GIANT_CHECK(draws.size() == 2);
    GIANT_CHECK(draws[0].level == 3); // coarse first
    GIANT_CHECK(draws[1].level == 0);
    GIANT_CHECK(draws[0].physical != draws[1].physical);
    const u32 drawn = s.entry_at(0, spot);
    GIANT_CHECK(has(drawn, ShadowPages::k_drawn_bit) && has(drawn, ShadowPages::k_draw_bit));
    GIANT_CHECK((drawn & ShadowPages::k_page_mask) == draws[1].physical);
    // The page's own coordinate holds the spot.
    const DVec3 l = s.to_light(spot);
    GIANT_CHECK(draws[1].page_x == i32(std::floor(l.x / s.page_size(0))));
    GIANT_CHECK(draws[1].page_y == i32(std::floor(l.y / s.page_size(0))));

    // The next frame: cached, nothing to draw, the draw bit gone.
    s.begin_frame(camera, k_up_sun);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).empty());
    const u32 cached = s.entry_at(0, spot);
    GIANT_CHECK(has(cached, ShadowPages::k_drawn_bit) && !has(cached, ShadowPages::k_draw_bit));
    GIANT_CHECK(s.stats().resident == 2);

    // The table says the same.
    std::vector<u32> table(s.levels() * ShadowPages::k_slots);
    s.write_table(table);
    u32 listed = 0;
    for (const u32 e : table) listed += e != ShadowPages::k_no_page ? 1u : 0u;
    GIANT_CHECK(listed == 2);
}

GIANT_TEST("shadow pages: windows follow the camera and pages that leave are freed") {
    ShadowPages s;
    DVec3 camera{0.0, 0.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    const DVec3 spot{0.25, 0.0, 0.25};
    Requests r(s);
    r.ask(s, 0, spot);
    r.ask(s, 5, spot);
    s.request(r.bits);
    s.plan(16);
    GIANT_CHECK(s.stats().resident == 2);
    // Every window holds the camera, the camera near its middle.
    for (u32 level = 0; level < s.levels(); ++level) {
        const DVec3 l = s.to_light(camera);
        const double pages = l.x / s.page_size(level) - double(s.window_x(level));
        GIANT_CHECK(pages >= 7.5 && pages < 8.5);
    }
    // 20 m on: level 0 (16 m across) has left the spot, level 5 (512 m) has not.
    camera = {20.0, 0.0, 20.0};
    s.begin_frame(camera, k_up_sun);
    GIANT_CHECK(s.entry_at(0, spot) == ShadowPages::k_no_page);
    GIANT_CHECK(has(s.entry_at(5, spot), ShadowPages::k_drawn_bit));
    GIANT_CHECK(s.stats().resident == 1);
    // Coming back finds the page gone: asked for again, drawn again.
    camera = {0.0, 0.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    s.request(r.bits);
    GIANT_CHECK(!has(s.entry_at(0, spot), ShadowPages::k_drawn_bit));
    GIANT_CHECK(s.plan(16).size() == 1);

    // Write_levels: the window's corner relative to the camera, small numbers far from the origin.
    camera = {30000.0, 0.0, -25000.0};
    s.begin_frame(camera, k_up_sun);
    std::vector<gpu::ShadowLevel> levels(s.levels());
    s.write_levels(levels, camera);
    for (u32 level = 0; level < s.levels(); ++level) {
        const double size = s.page_size(level);
        GIANT_CHECK(levels[level].origin[0] <= -7.5 * size + 1e-3 && levels[level].origin[0] > -8.5 * size);
        GIANT_CHECK(levels[level].origin[1] <= -7.5 * size + 1e-3 && levels[level].origin[1] > -8.5 * size);
        GIANT_CHECK(levels[level].page[0] == s.window_x(level));
        GIANT_CHECK_NEAR(levels[level].page_size, size, 1e-6 * size);
    }
}

GIANT_TEST("shadow pages: a change dirties the pages under it, on every level") {
    ShadowPages s;
    const DVec3 camera{0.0, 2.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    const DVec3 a{-3.5, 0.0, -3.5};
    const DVec3 b{3.5, 0.0, 3.5};
    Requests r(s);
    r.ask(s, 0, a);
    r.ask(s, 0, b);
    r.ask(s, 6, a);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).size() == 3);
    s.begin_frame(camera, k_up_sun);
    // A box over `a` only (tall: the sun is straight up, height does not matter).
    s.invalidate(a - DVec3{0.1, 50.0, 0.1}, a + DVec3{0.1, 50.0, 0.1});
    s.request(r.bits);
    const std::vector<ShadowPages::Draw> draws = s.plan(16);
    GIANT_CHECK(draws.size() == 2); // a's level 0 page and the level 6 page
    GIANT_CHECK(draws[0].level == 6 && draws[1].level == 0);
    GIANT_CHECK(has(s.entry_at(0, b), ShadowPages::k_drawn_bit) && !has(s.entry_at(0, b), ShadowPages::k_draw_bit));
    // A dirty page keeps reading as drawn (old content) until redrawn.
    s.begin_frame(camera, k_up_sun);
    s.invalidate_all();
    GIANT_CHECK(has(s.entry_at(0, a), ShadowPages::k_drawn_bit));
    GIANT_CHECK(s.plan(1).size() == 1);
    GIANT_CHECK(s.stats().waiting == 2);
    // Empty and NaN boxes dirty nothing.
    s.begin_frame(camera, k_up_sun);
    s.plan(16);
    s.begin_frame(camera, k_up_sun);
    s.invalidate(DVec3{1.0, 1.0, 1.0}, DVec3{0.0, 0.0, 0.0});
    s.invalidate(DVec3{std::nan(""), 0.0, 0.0}, DVec3{1.0, 1.0, 1.0});
    GIANT_CHECK(s.plan(16).empty());
    // On some levels only: levels 0 to 2 leave the level 6 page be, 6 on leave level 0's;
    // none, or past the last, nothing; a count past the end is the rest.
    const DVec3 tall{0.1, 50.0, 0.1};
    s.begin_frame(camera, k_up_sun);
    s.invalidate(a - tall, a + tall, 0, 3);
    s.invalidate(a - tall, a + tall, 3, 0);
    s.invalidate(a - tall, a + tall, s.levels(), 4);
    s.request(r.bits);
    std::vector<ShadowPages::Draw> some = s.plan(16);
    GIANT_CHECK(some.size() == 1 && some[0].level == 0);
    s.begin_frame(camera, k_up_sun);
    s.invalidate(a - tall, a + tall, 6, 1000);
    s.request(r.bits);
    some = s.plan(16);
    GIANT_CHECK(some.size() == 1 && some[0].level == 6);
    s.begin_frame(camera, k_up_sun);
    s.invalidate(a - tall, a + tall, 1, 5); // levels 1 to 5: neither
    s.invalidate(DVec3{std::nan(""), 0.0, 0.0}, DVec3{1.0, 1.0, 1.0}, 0, 3);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).empty());
}

GIANT_TEST("shadow pages: pages under swaying things are drawn again in turn, on levels fine enough") {
    ShadowPages s;
    const DVec3 camera{0.0, 2.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    const DVec3 a{-3.5, 0.0, -3.5};
    const DVec3 b{3.5, 0.0, 3.5};
    Requests r(s);
    r.ask(s, 0, a);
    r.ask(s, 0, b);
    r.ask(s, 6, a);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).size() == 3);
    const DVec3 tall{0.1, 50.0, 0.1};
    // Swaying 10 cm: level 0's texels (8 mm) show it, level 6's (half a
    // metre) do not. No sway budget: nothing.
    s.begin_frame(camera, k_up_sun);
    s.sway(a - tall, a + tall, 0.1f);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).empty());
    s.begin_frame(camera, k_up_sun);
    s.sway(a - tall, a + tall, 0.1f);
    s.request(r.bits);
    std::vector<ShadowPages::Draw> draws = s.plan(16, 8);
    GIANT_CHECK(draws.size() == 1 && draws[0].level == 0);
    GIANT_CHECK(s.stats().swayed == 1 && s.stats().drawn == 1);
    GIANT_CHECK(has(s.entry_at(0, a), ShadowPages::k_draw_bit) && !has(s.entry_at(6, a), ShadowPages::k_draw_bit));
    // Two pages sway, one a frame: they take turns, longest drawn first.
    u32 a_drawn = 0, b_drawn = 0;
    for (int frame = 0; frame < 6; ++frame) {
        s.begin_frame(camera, k_up_sun);
        s.sway(a - tall, a + tall, 0.1f);
        s.sway(b - tall, b + tall, 0.1f);
        s.request(r.bits);
        draws = s.plan(16, 1);
        GIANT_CHECK(draws.size() == 1);
        a_drawn += has(s.entry_at(0, a), ShadowPages::k_draw_bit) ? 1u : 0u;
        b_drawn += has(s.entry_at(0, b), ShadowPages::k_draw_bit) ? 1u : 0u;
    }
    GIANT_CHECK(a_drawn == 3 && b_drawn == 3);
    // A page dirty for another reason is drawn once, not twice.
    s.begin_frame(camera, k_up_sun);
    s.invalidate(a - tall, a + tall);
    s.sway(a - tall, a + tall, 0.1f);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16, 8).size() == 2); // a's two pages, by the change
    // Swaying a metre reaches level 6 too; bad boxes and reaches do nothing.
    s.begin_frame(camera, k_up_sun);
    s.sway(a - tall, a + tall, 1.0f);
    s.sway(DVec3{1.0, 1.0, 1.0}, DVec3{0.0, 0.0, 0.0}, 1.0f);
    s.sway(b - tall, b + tall, std::nanf(""));
    s.sway(b - tall, b + tall, 0.0f);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16, 8).size() == 2);
    // Pages shading stopped asking for are not drawn again for swaying.
    for (int frame = 0; frame < 40; ++frame) {
        s.begin_frame(camera, k_up_sun);
        s.plan(16);
    }
    s.begin_frame(camera, k_up_sun);
    s.sway(a - tall, a + tall, 1.0f);
    GIANT_CHECK(s.plan(16, 8).empty());
}

GIANT_TEST("shadow pages: a new sun direction dirties everything") {
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    Requests r(s);
    for (u32 level = 0; level < 4; ++level) r.ask(s, level, camera);
    s.request(r.bits);
    GIANT_CHECK(s.plan(64).size() == 4);
    s.begin_frame(camera, Vec3{0.3f, 0.9f, 0.1f});
    GIANT_CHECK(s.plan(64).size() == 4);
    s.begin_frame(camera, Vec3{0.3f, 0.9f, 0.1f});
    GIANT_CHECK(s.plan(64).empty());
}

GIANT_TEST("shadow pages: a sun step keeps the old view standing in until the new one is drawn") {
    ShadowPages s;
    const DVec3 camera{100.0, 0.0, 200.0};
    const Vec3 sun = normalize_or_zero(Vec3{0.2f, 0.9f, 0.1f});
    s.begin_frame(camera, sun);
    Requests r(s);
    for (u32 level = 0; level < 6; ++level) r.ask(s, level, camera);
    s.request(r.bits);
    GIANT_CHECK(s.plan(64).size() == 6);
    GIANT_CHECK(!s.has_previous() && s.stats().resident == 6);
    std::vector<u32> table(2 * size_t{s.levels()} * ShadowPages::k_slots);
    s.write_table(table);
    GIANT_CHECK(table[size_t{s.levels()} * ShadowPages::k_slots] == ShadowPages::k_no_page);
    // A step of the sun: the drawn pages are the previous view's now, the
    // same pages asked for again at once in the new one, not drawn yet.
    const Vec3 moved = normalize_or_zero(Vec3{0.21f, 0.9f, 0.1f});
    s.begin_frame(camera, moved);
    GIANT_CHECK(s.has_previous());
    for (u32 level = 0; level < 6; ++level) {
        GIANT_CHECK(has(s.previous_entry_at(level, camera), ShadowPages::k_drawn_bit));
        GIANT_CHECK(s.entry_at(level, camera) != ShadowPages::k_no_page);
        GIANT_CHECK(!has(s.entry_at(level, camera), ShadowPages::k_drawn_bit));
    }
    GIANT_CHECK(s.stats().resident == 12);
    // Its table and levels go after the current view's.
    s.write_table(table);
    usize held = 0;
    for (usize i = size_t{s.levels()} * ShadowPages::k_slots; i < table.size(); ++i) {
        held += has(table[i], ShadowPages::k_drawn_bit) ? 1u : 0u;
    }
    GIANT_CHECK(held == 6);
    std::vector<gpu::ShadowLevel> levels(2 * size_t{s.levels()});
    s.write_levels(levels, camera);
    const ShadowPages::Basis& before = s.previous_basis();
    const double size = s.page_size(0);
    GIANT_CHECK(levels[s.levels()].page_size == static_cast<float>(size));
    const float corner = static_cast<float>(double(levels[s.levels()].page[0]) * size - dot(camera, before.x));
    GIANT_CHECK(std::fabs(levels[s.levels()].origin[0] - corner) < 1e-3f);
    // Drawn a few at a time: the previous view stays while any is still to
    // come, and a few frames more (shading's requests in the new view)...
    GIANT_CHECK(s.plan(4).size() == 4);
    GIANT_CHECK(s.has_previous());
    s.begin_frame(camera, moved);
    GIANT_CHECK(s.plan(4).size() == 2);
    GIANT_CHECK(s.has_previous());
    // ...then shading fades to the new view, and it is given back.
    for (u64 f = 0; f < ShadowPages::k_previous_min_frames + ShadowPages::k_fade_frames; ++f) {
        s.begin_frame(camera, moved);
        s.plan(4);
    }
    GIANT_CHECK(!s.has_previous());
    GIANT_CHECK(s.stats().resident == 6);
    for (u32 level = 0; level < 6; ++level) GIANT_CHECK(has(s.entry_at(level, camera), ShadowPages::k_drawn_bit));
}

GIANT_TEST("shadow pages: the previous view gives its pages up coarse first and only as asked, and outlasts a thinner view") {
    ShadowDesc desc;
    desc.pool_pages = 4;
    ShadowPages s(desc);
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 a = normalize_or_zero(Vec3{0.0f, 1.0f, 0.1f});
    const Vec3 b = normalize_or_zero(Vec3{0.0f, 1.0f, 0.12f});
    const Vec3 c = normalize_or_zero(Vec3{0.0f, 1.0f, 0.14f});
    s.begin_frame(camera, a);
    Requests r(s);
    for (u32 level = 0; level < 3; ++level) r.ask(s, level, camera);
    s.request(r.bits);
    s.plan(16);
    // A step: the 3 drawn held by the previous view; asked again in the
    // new view only into the pool's free page (none of the previous view's
    // goes before anything is drawn).
    s.begin_frame(camera, b);
    GIANT_CHECK(s.has_previous() && s.stats().resident == 4 && s.stats().missing == 0);
    GIANT_CHECK(s.entry_at(0, camera) != ShadowPages::k_no_page);
    for (u32 level = 0; level < 3; ++level) GIANT_CHECK(has(s.previous_entry_at(level, camera), ShadowPages::k_drawn_bit));
    // Shading asks for the rest: the previous view makes room, coarse levels first.
    Requests again(s);
    for (u32 level = 0; level < 3; ++level) again.ask(s, level, camera);
    s.request(again.bits);
    for (u32 level = 0; level < 3; ++level) GIANT_CHECK(s.entry_at(level, camera) != ShadowPages::k_no_page);
    GIANT_CHECK(has(s.previous_entry_at(0, camera), ShadowPages::k_drawn_bit));
    GIANT_CHECK(s.previous_entry_at(1, camera) == ShadowPages::k_no_page);
    GIANT_CHECK(s.previous_entry_at(2, camera) == ShadowPages::k_no_page);
    // Another step before the new view was drawn: the previous view (more
    // drawn) stays, the thinner one's pages go; nothing leaks.
    s.begin_frame(camera, c);
    GIANT_CHECK(s.has_previous() && has(s.previous_entry_at(0, camera), ShadowPages::k_drawn_bit));
    GIANT_CHECK(s.stats().resident == 4);
    s.plan(16);
    s.begin_frame(camera, b);
    GIANT_CHECK(s.has_previous());
    // Not drawn for long (no budget asks it away): given back in time.
    for (u64 f = 0; f <= ShadowPages::k_previous_frames + 1; ++f) s.begin_frame(camera, b);
    GIANT_CHECK(!s.has_previous());
    GIANT_CHECK(s.stats().resident <= 4);
}

GIANT_TEST("shadow pages: a sun step with the pool over half full keeps the finest levels standing in") {
    ShadowPages s; // 1024 pages
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 sun = normalize_or_zero(Vec3{0.1f, 1.0f, 0.1f});
    s.begin_frame(camera, sun);
    Requests r(s);
    for (u32 level = 0; level < 3; ++level) {
        for (u32 word = 0; word < 8; ++word) r.bits[level * 8 + word] = ~0u; // whole windows
    }
    s.request(r.bits);
    for (int f = 0; f < 20; ++f) s.plan(64);
    GIANT_CHECK(s.stats().resident == 768);
    const Vec3 moved = normalize_or_zero(Vec3{0.105f, 1.0f, 0.1f});
    s.begin_frame(camera, moved);
    GIANT_CHECK(s.has_previous() && s.stats().missing == 0);
    // All 768 still held by the previous view; the new view got the 256 free.
    usize held[3] = {};
    for (u32 level = 0; level < 3; ++level) {
        for (u32 slot = 0; slot < ShadowPages::k_slots; ++slot) {
            const double size = s.page_size(level);
            const DVec3 at = s.previous_basis().x * ((double(slot % 16) - 7.5) * size) +
                             s.previous_basis().y * ((double(slot / 16) - 7.5) * size);
            held[level] += has(s.previous_entry_at(level, at), ShadowPages::k_drawn_bit) ? 1u : 0u;
        }
    }
    GIANT_CHECK(held[0] == 256 && held[1] == 256 && held[2] == 256);
    GIANT_CHECK(s.stats().resident == 1024);
    // Shading asks for everything: a budget a frame comes from the previous
    // view, coarse first: level 0 stays while the new view fills in.
    s.request(r.bits);
    GIANT_CHECK(has(s.previous_entry_at(0, camera), ShadowPages::k_drawn_bit));
}

GIANT_TEST("shadow pages: a previous view kept over a thinner one still waits for the newest view's requests") {
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 suns[] = {normalize_or_zero(Vec3{0.0f, 1.0f, 0.1f}), normalize_or_zero(Vec3{0.0f, 1.0f, 0.12f}),
                         normalize_or_zero(Vec3{0.0f, 1.0f, 0.14f})};
    s.begin_frame(camera, suns[0]);
    Requests all(s);
    for (u32 word = 0; word < 16; ++word) all.bits[word] = ~0u; // levels 0 and 1 whole
    s.request(all.bits);
    for (int f = 0; f < 10; ++f) s.plan(64);
    // A step (the full view kept), 64 of the new view's 512 pages drawn,
    // and a second step: the full view stays...
    s.begin_frame(camera, suns[1]);
    s.plan(64);
    s.begin_frame(camera, suns[2]);
    GIANT_CHECK(s.has_previous());
    // ...for the newest view's first frames, though its pages are drawn.
    for (u64 f = 0; f < ShadowPages::k_previous_min_frames; ++f) {
        s.plan(512);
        GIANT_CHECK(s.has_previous());
        s.begin_frame(camera, suns[2]);
    }
    s.plan(512);
    GIANT_CHECK(s.has_previous()); // (frame since + 3: its requests just back)
    GIANT_CHECK(s.current_weight() == 1.0f); // (older than a step: it only stands in)
    // Then as long as a fade takes, and it is given back.
    for (u64 f = 0; f < ShadowPages::k_fade_frames; ++f) {
        s.begin_frame(camera, suns[2]);
        s.plan(512);
        GIANT_CHECK(s.has_previous() && s.current_weight() == 1.0f);
    }
    s.begin_frame(camera, suns[2]);
    s.plan(512);
    GIANT_CHECK(!s.has_previous());
}

GIANT_TEST("shadow pages: a sun step shows the old view whole until the new one is drawn, then fades over") {
    // (Handed over page by page, a shadow the step moved showed part at its
    // old place and part at its new for a few frames, cut along page edges:
    // squares of shadow blinking in open ground at every step of the sun.)
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 sun = normalize_or_zero(Vec3{0.3f, 0.5f, 0.1f});
    s.begin_frame(camera, sun);
    GIANT_CHECK(s.current_weight() == 1.0f); // (no previous view: the current alone)
    Requests r(s);
    for (u32 word = 0; word < 16; ++word) r.bits[word] = ~0u; // levels 0 and 1 whole: 512 pages
    s.request(r.bits);
    for (int f = 0; f < 10; ++f) {
        s.begin_frame(camera, sun);
        s.request(r.bits);
        s.plan(64);
    }
    GIANT_CHECK(s.stats().waiting == 0 && s.current_weight() == 1.0f);
    // A step: 512 pages to draw again, 64 a frame. While any waits, none of
    // the new view shows where the old one has a page.
    const Vec3 moved = normalize_or_zero(Vec3{0.305f, 0.5f, 0.1f});
    s.begin_frame(camera, moved);
    u32 building = 0;
    for (;; ++building) {
        GIANT_CHECK(s.has_previous() && s.current_weight() == 0.0f);
        s.request(r.bits);
        s.plan(64);
        if (s.current_weight() > 0.0f || building > 100) break;
        s.begin_frame(camera, moved);
    }
    GIANT_CHECK(building >= 7 && building <= 100); // (512 pages at 64 a frame)
    GIANT_CHECK(s.stats().waiting == 0);
    // The fade: the weight rises every frame, both views held, to 1 as the old one is given back.
    float last = 0.0f;
    for (u64 f = 0; f < ShadowPages::k_fade_frames; ++f) {
        GIANT_CHECK(s.has_previous());
        GIANT_CHECK(s.current_weight() > last && s.current_weight() < 1.0f);
        last = s.current_weight();
        s.begin_frame(camera, moved);
        s.request(r.bits);
        s.plan(64);
    }
    GIANT_CHECK(!s.has_previous() && s.current_weight() == 1.0f);
    GIANT_CHECK(s.stats().resident == 512);
    // A step during a fade starts over from the view that was fading in.
    s.begin_frame(camera, sun);
    for (int f = 0; f < 200 && s.current_weight() == 0.0f; ++f) {
        s.request(r.bits);
        s.plan(64);
        s.begin_frame(camera, sun);
    }
    GIANT_CHECK(s.has_previous() && s.current_weight() > 0.0f);
    s.begin_frame(camera, moved);
    GIANT_CHECK(s.has_previous() && s.current_weight() == 0.0f);
}

GIANT_TEST("shadow pages: a camera asking for new pages all the time does not hold the fade off") {
    ShadowDesc desc;
    desc.pool_pages = 4096; // (room for both views and the new pages)
    ShadowPages s(desc);
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 sun = normalize_or_zero(Vec3{0.3f, 0.5f, 0.1f});
    s.begin_frame(camera, sun);
    Requests r(s);
    for (u32 word = 8; word < 24; ++word) r.bits[word] = ~0u; // levels 1 and 2 whole: 512 pages
    s.request(r.bits);
    for (int f = 0; f < 10; ++f) s.plan(64);
    GIANT_CHECK(s.stats().waiting == 0);
    const Vec3 moved = normalize_or_zero(Vec3{0.305f, 0.5f, 0.1f});
    s.begin_frame(camera, moved);
    // The view's own 512 pages take 8 frames at 64 a frame. From its 8th
    // frame on shading asks for four more pages (of level 0) every frame,
    // and one page a frame is drawn: a budget that does not catch up.
    u32 next = 0;
    u32 frames = 0;
    for (; frames < 400 && s.has_previous(); ++frames) {
        if (frames >= ShadowPages::k_step_frames + 1) {
            for (int k = 0; k < 4 && next < ShadowPages::k_slots; ++k, ++next) {
                r.bits[next / 32] |= 1u << (next % 32);
            }
        }
        s.request(r.bits);
        s.plan(frames < 8 ? 64 : 1);
        s.begin_frame(camera, moved);
    }
    // (The view's own pages, then the fade: not until the late ones are drawn, nor the 600 frame limit.)
    GIANT_CHECK(frames <= 10 + ShadowPages::k_fade_frames);
    GIANT_CHECK(s.stats().resident > 512); // (pages were still arriving: they did not hold it)
}

GIANT_TEST("shadow pages: a previous view older than a step only stands in; a new depth anchor has no fade") {
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 suns[] = {normalize_or_zero(Vec3{0.0f, 1.0f, 0.1f}), normalize_or_zero(Vec3{0.0f, 1.0f, 0.12f}),
                         normalize_or_zero(Vec3{0.0f, 1.0f, 0.14f})};
    s.begin_frame(camera, suns[0]);
    Requests all(s);
    for (u32 word = 0; word < 16; ++word) all.bits[word] = ~0u;
    s.request(all.bits);
    for (int f = 0; f < 10; ++f) s.plan(64);
    // Two steps a frame apart (the time of day dragged): the first view
    // is kept over the second, which drew nothing, and only stands in:
    // the current view's pages show as they are drawn (weight 1), or the
    // shadows would stay at the first sun for as long as the steps go on.
    s.begin_frame(camera, suns[1]);
    GIANT_CHECK(s.has_previous() && s.current_weight() == 0.0f);
    s.plan(64);
    s.begin_frame(camera, suns[2]);
    GIANT_CHECK(s.has_previous() && s.current_weight() == 1.0f);
    for (int f = 0; f < 40 && s.has_previous(); ++f) {
        s.request(all.bits);
        s.plan(64);
        GIANT_CHECK(s.current_weight() == 1.0f);
        s.begin_frame(camera, suns[2]);
    }
    GIANT_CHECK(!s.has_previous());
    // A new depth anchor (the camera a long way along the light): the same
    // sun, so the old view is given back as soon as the new one is whole.
    const DVec3 far_off = camera + s.basis().z * (double(s.desc().depth_range) * 0.3);
    for (int f = 0; f < 5; ++f) {
        s.begin_frame(far_off, suns[2]);
        s.request(all.bits);
        s.plan(64);
    }
    s.begin_frame(far_off, suns[2]);
    bool faded = false;
    for (int f = 0; f < 40 && s.has_previous(); ++f) {
        s.request(all.bits);
        s.plan(64);
        faded = faded || (s.has_previous() && s.current_weight() > 0.0f);
        s.begin_frame(far_off, suns[2]);
    }
    GIANT_CHECK(!s.has_previous() && !faded);
}

GIANT_TEST("shadow pages: a sun step keeps only the pages used lately, so both views fit") {
    // (Measured in the sandbox's town: every page ever asked for was held
    // as the previous view, the new view found no room, and pages asked
    // for went missing at every step of the sun.)
    ShadowPages s; // 1024 pages
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 sun = normalize_or_zero(Vec3{0.3f, 0.5f, 0.1f});
    s.begin_frame(camera, sun);
    Requests all(s);
    for (u32 word = 0; word < 24; ++word) all.bits[word] = ~0u; // levels 0 to 2 whole: 768 pages
    s.request(all.bits);
    for (int f = 0; f < 14; ++f) s.plan(64);
    GIANT_CHECK(s.stats().resident == 768 && s.stats().waiting == 0);
    // The view turns away: for a while only level 2 is asked for (256 pages).
    Requests some(s);
    for (u32 word = 16; word < 24; ++word) some.bits[word] = ~0u;
    for (u64 f = 0; f < 40; ++f) {
        s.begin_frame(camera, sun);
        s.request(some.bits);
        s.plan(64);
    }
    GIANT_CHECK(s.stats().resident == 768); // (cached: nothing needed their room)
    // A step: the previous view holds the 256 in use, the new view the same 256, the rest are free.
    const Vec3 moved = normalize_or_zero(Vec3{0.305f, 0.5f, 0.1f});
    s.begin_frame(camera, moved);
    GIANT_CHECK(s.has_previous() && s.stats().resident == 512 && s.stats().missing == 0);
    GIANT_CHECK(has(s.previous_entry_at(2, camera), ShadowPages::k_drawn_bit));
    GIANT_CHECK(s.previous_entry_at(0, camera) == ShadowPages::k_no_page);
    GIANT_CHECK(s.entry_at(2, camera) != ShadowPages::k_no_page);
    s.request(some.bits);
    GIANT_CHECK(s.stats().missing == 0);
    GIANT_CHECK(has(s.previous_entry_at(2, camera), ShadowPages::k_drawn_bit)); // (none given up for room)
}

GIANT_TEST("shadow pages: with no requests back for a while, a sun step keeps every drawn page") {
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 sun = normalize_or_zero(Vec3{0.3f, 0.5f, 0.1f});
    s.begin_frame(camera, sun);
    Requests r(s);
    for (u32 level = 0; level < 4; ++level) r.ask(s, level, camera);
    s.request(r.bits);
    s.plan(64);
    // (The GPU's readbacks held up: frames go by with no requests at all.)
    for (int f = 0; f < 40; ++f) {
        s.begin_frame(camera, sun);
        s.plan(64);
    }
    s.begin_frame(camera, normalize_or_zero(Vec3{0.305f, 0.5f, 0.1f}));
    GIANT_CHECK(s.has_previous());
    for (u32 level = 0; level < 4; ++level) {
        GIANT_CHECK(has(s.previous_entry_at(level, camera), ShadowPages::k_drawn_bit));
    }
}

GIANT_TEST("shadow pages: a step during a fade never goes back to the view before") {
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const Vec3 suns[] = {normalize_or_zero(Vec3{0.0f, 1.0f, 0.1f}), normalize_or_zero(Vec3{0.0f, 1.0f, 0.12f}),
                         normalize_or_zero(Vec3{0.0f, 1.0f, 0.14f})};
    s.begin_frame(camera, suns[0]);
    Requests all(s);
    for (u32 word = 0; word < 16; ++word) all.bits[word] = ~0u; // levels 0 and 1 whole
    s.request(all.bits);
    for (int f = 0; f < 10; ++f) s.plan(64);
    // Only one page asked for from now on: the next view is thinner (it
    // holds fewer drawn pages than the one before it).
    Requests one(s);
    one.ask(s, 0, camera);
    for (int f = 0; f < 40; ++f) {
        s.begin_frame(camera, suns[0]);
        s.request(one.bits);
        s.plan(64);
    }
    s.begin_frame(camera, suns[1]);
    for (int f = 0; f < 50 && s.current_weight() == 0.0f; ++f) {
        s.request(one.bits);
        s.plan(64);
        if (s.current_weight() == 0.0f) s.begin_frame(camera, suns[1]);
    }
    GIANT_CHECK(s.has_previous() && s.current_weight() > 0.0f && s.current_weight() < 1.0f);
    // A step now: the previous view is the one that was fading in (its sun), not the first.
    s.begin_frame(camera, suns[2]);
    GIANT_CHECK(s.has_previous() && s.current_weight() == 0.0f);
    const ShadowPages::Basis was = ShadowPages::basis_for(suns[1]);
    GIANT_CHECK(length(s.previous_basis().z - was.z) < 1e-9);
}

GIANT_TEST("shadow pages: a full pool gives the page used longest ago") {
    ShadowDesc desc;
    desc.pool_pages = 3;
    ShadowPages s(desc);
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 spots[] = {{-5.5, 0.0, -3.5}, {-3.5, 0.0, -3.5}, {-1.5, 0.0, -3.5}, {1.5, 0.0, -3.5}}; // (inside the 16 m window however it is turned)
    for (u32 i = 0; i < 3; ++i) {
        s.begin_frame(camera, k_up_sun);
        Requests r(s);
        r.ask(s, 0, spots[i]);
        if (i == 2) r.ask(s, 0, spots[0]); // spots[0] used again: spots[1] is now the oldest
        s.request(r.bits);
        s.plan(16);
    }
    GIANT_CHECK(s.stats().resident == 3);
    s.begin_frame(camera, k_up_sun);
    Requests r(s);
    r.ask(s, 0, spots[3]);
    s.request(r.bits);
    GIANT_CHECK(s.entry_at(0, spots[1]) == ShadowPages::k_no_page);
    GIANT_CHECK(s.entry_at(0, spots[0]) != ShadowPages::k_no_page);
    GIANT_CHECK(s.entry_at(0, spots[3]) != ShadowPages::k_no_page);
    GIANT_CHECK(s.stats().missing == 0);
    // All in use at once: one has to go without.
    s.begin_frame(camera, k_up_sun);
    Requests all(s);
    for (const DVec3& p : spots) all.ask(s, 0, p);
    s.request(all.bits);
    GIANT_CHECK(s.stats().resident == 3);
    GIANT_CHECK(s.stats().missing == 1);
    // The pages already there and asked for keep their room: the new one goes without.
    GIANT_CHECK(s.entry_at(0, spots[1]) == ShadowPages::k_no_page);
    GIANT_CHECK(has(s.entry_at(0, spots[2]), ShadowPages::k_drawn_bit));
}

GIANT_TEST("shadow pages: budgets draw new pages first, then coarse levels, at least one") {
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    Requests first(s);
    first.ask(s, 0, camera);
    s.request(first.bits);
    s.plan(16);
    s.begin_frame(camera, k_up_sun);
    s.invalidate_all(); // level 0 dirty, drawn before
    Requests more(s);
    more.ask(s, 0, camera);
    more.ask(s, 1, camera);
    more.ask(s, 4, camera);
    s.request(more.bits);
    std::vector<ShadowPages::Draw> d = s.plan(0); // 0 still draws one
    GIANT_CHECK(d.size() == 1 && d[0].level == 4);
    GIANT_CHECK(s.stats().waiting == 2);
    s.begin_frame(camera, k_up_sun);
    d = s.plan(1);
    GIANT_CHECK(d.size() == 1 && d[0].level == 1); // never drawn beats dirty
    s.begin_frame(camera, k_up_sun);
    d = s.plan(1);
    GIANT_CHECK(d.size() == 1 && d[0].level == 0);
    GIANT_CHECK(s.stats().waiting == 0);
}

GIANT_TEST("shadow pages: tracking casters dirties where they were and where they are") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    const ShadowPages::MeshLookup meshes = [&](MeshId id) { return id == 1 ? &cube : nullptr; };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 a{-5.5, 0.0, -5.5};
    const DVec3 b{5.5, 0.0, 5.5};
    const DVec3 c{-5.5, 0.0, 5.5};
    std::vector<Instance> instances(1);
    instances[0].position = a;
    instances[0].mesh = 1;
    s.begin_frame(camera, k_up_sun);
    s.track(instances, {}, {}, 1, meshes);
    Requests r(s);
    r.ask(s, 0, a);
    r.ask(s, 0, b);
    r.ask(s, 0, c);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).size() == 3);
    const auto settle = [&] {
        s.begin_frame(camera, k_up_sun);
        s.track(instances, {}, {}, 1, meshes);
        s.request(r.bits);
        return s.plan(16);
    };
    GIANT_CHECK(settle().empty());
    // A new material changes no shadow.
    instances[0].material = 3;
    GIANT_CHECK(settle().empty());
    // Moved from a to b: both redrawn, c not.
    instances[0].position = b;
    std::vector<ShadowPages::Draw> d = settle();
    GIANT_CHECK(d.size() == 2);
    GIANT_CHECK(has(s.entry_at(0, a), ShadowPages::k_draw_bit) && has(s.entry_at(0, b), ShadowPages::k_draw_bit));
    GIANT_CHECK(!has(s.entry_at(0, c), ShadowPages::k_draw_bit));
    // An unknown mesh casts nothing: only where it was (b) is redrawn.
    instances[0].mesh = 7;
    d = settle();
    GIANT_CHECK(d.size() == 1 && has(s.entry_at(0, b), ShadowPages::k_draw_bit));
    // Added at c, then removed.
    instances[0].mesh = 1;
    settle();
    instances.push_back(instances[0]);
    instances[1].position = c;
    d = settle();
    GIANT_CHECK(d.size() == 1 && has(s.entry_at(0, c), ShadowPages::k_draw_bit));
    instances.pop_back();
    d = settle();
    GIANT_CHECK(d.size() == 1 && has(s.entry_at(0, c), ShadowPages::k_draw_bit));
    GIANT_CHECK(settle().empty());
    // A new mesh table that leaves the bounds alone dirties nothing.
    s.begin_frame(camera, k_up_sun);
    s.track(instances, {}, {}, 2, meshes);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).empty());
}

GIANT_TEST("shadow pages: many changes at once dirty everything") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    const ShadowPages::MeshLookup meshes = [&](MeshId) { return &cube; };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    std::vector<Instance> instances(300);
    for (u32 i = 0; i < instances.size(); ++i) {
        instances[i].position = {5000.0 + i * 40.0, 0.0, 5000.0}; // far from every page asked for, a square each
        instances[i].mesh = 1;
    }
    s.begin_frame(camera, k_up_sun);
    s.track(instances, {}, {}, 1, meshes);
    Requests r(s);
    r.ask(s, 0, camera);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).size() == 1);
    // A few moving far away: the page near the camera is left alone.
    for (u32 i = 0; i < 10; ++i) instances[i].position.y += 1.0;
    s.begin_frame(camera, k_up_sun);
    s.track(instances, {}, {}, 1, meshes);
    GIANT_CHECK(s.plan(16).empty());
    // All of them: too many squares to list, so everything is redrawn.
    for (Instance& in : instances) in.position.y += 1.0;
    s.begin_frame(camera, k_up_sun);
    s.track(instances, {}, {}, 1, meshes);
    GIANT_CHECK(s.plan(16).size() == 1);
    // Thousands arriving in a few squares far away (a scatter cell): gathered,
    // so the page near the camera is left alone.
    std::vector<Instance> more = instances;
    for (u32 i = 0; i < 3000; ++i) {
        Instance in;
        in.position = {-5000.0 + (i % 60) * 1.0, 0.0, -5000.0 + (i / 60) * 1.0};
        in.mesh = 1;
        more.push_back(in);
    }
    s.begin_frame(camera, k_up_sun);
    s.track(more, {}, {}, 1, meshes);
    GIANT_CHECK(s.plan(16).empty());
}

GIANT_TEST("shadow pages: a caster that starts or stops being drawn dirties its pages") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    const ShadowPages::MeshLookup meshes = [&](MeshId) { return &cube; };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    std::vector<Instance> instances(2);
    instances[0].position = {-5.5, 0.0, -5.5};
    instances[1].position = {5.5, 0.0, 5.5};
    std::vector<u8> casts{1, 1};
    s.begin_frame(camera, k_up_sun);
    s.track(instances, {}, casts, 1, meshes);
    Requests r(s);
    r.ask(s, 0, instances[0].position);
    r.ask(s, 0, instances[1].position);
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).size() == 2);
    const auto frame = [&] {
        s.begin_frame(camera, k_up_sun);
        s.track(instances, {}, casts, 1, meshes);
        return s.plan(16);
    };
    GIANT_CHECK(frame().empty());
    casts[1] = 0; // left to the voxel world, say
    std::vector<ShadowPages::Draw> d = frame();
    GIANT_CHECK(d.size() == 1 && has(s.entry_at(0, instances[1].position), ShadowPages::k_draw_bit));
    GIANT_CHECK(frame().empty());
    // Moving while not cast dirties nothing.
    instances[1].position.y += 3.0;
    GIANT_CHECK(frame().empty());
    casts[1] = 1;
    d = frame();
    GIANT_CHECK(d.size() == 1 && has(s.entry_at(0, instances[1].position), ShadowPages::k_draw_bit));
}

GIANT_TEST("shadow pages: every level gets its turn however often things change") {
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    Requests r(s);
    for (u32 level = 0; level < 6; ++level) r.ask(s, level, camera);
    s.request(r.bits);
    GIANT_CHECK(s.plan(64).size() == 6);
    // Everything changes every frame (a giant walking through), one page a frame.
    std::vector<u32> drawn(6, 0);
    for (int f = 0; f < 6; ++f) {
        s.begin_frame(camera, k_up_sun);
        s.invalidate_all();
        s.request(r.bits);
        for (const ShadowPages::Draw& d : s.plan(1)) ++drawn[d.level];
    }
    for (u32 level = 0; level < 6; ++level) GIANT_CHECK(drawn[level] == 1);
}

GIANT_TEST("shadow pages: pages not asked for lately wait; old requests for moved windows are dropped") {
    ShadowPages s;
    DVec3 camera{0.0, 0.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    Requests r(s);
    r.ask(s, 0, camera);
    s.request(r.bits);
    s.plan(16);
    for (int f = 0; f < 40; ++f) s.begin_frame(camera, k_up_sun); // not asked for since
    s.invalidate_all();
    GIANT_CHECK(s.plan(16).empty() && s.stats().waiting == 0); // drawn and stale: waits to be asked
    s.request(r.bits); // asked for again: drawn
    GIANT_CHECK(s.plan(16).size() == 1);
    // Requests made while the window was elsewhere: the slot holds another page now.
    const ShadowPages::Windows before = s.windows();
    Requests here(s);
    here.ask(s, 0, camera + DVec3{0.0, 0.0, 6.5}); // light x = -6.5: near the window's low edge
    camera = {0.0, 0.0, -9.0};                     // light x +9: the window moves by 9 pages
    s.begin_frame(camera, k_up_sun);
    const u32 before_resident = s.stats().resident;
    s.request(here.bits, &before);
    GIANT_CHECK(s.stats().resident == before_resident); // dropped, not taken for the page now in that slot
    const ShadowPages::Windows now = s.windows();
    Requests fresh(s);
    fresh.ask(s, 0, camera);
    s.request(fresh.bits, &now);
    GIANT_CHECK(s.stats().resident == before_resident + 1);
}

GIANT_TEST("shadow pages: depths come from an anchor; tiny sun moves are not taken up") {
    ShadowPages s;
    const Vec3 sun = normalize_or_zero(Vec3{0.0f, 0.7f, 0.7f});
    DVec3 camera{0.0, 0.0, 0.0};
    s.begin_frame(camera, sun);
    GIANT_CHECK_NEAR(s.depth_offset(camera), 0.0, 1e-12);
    Requests r(s);
    r.ask(s, 0, camera);
    s.request(r.bits);
    s.plan(16);
    // Walking towards the sun: depths keep their anchor, cached pages stay.
    camera = camera + DVec3{sun.x, sun.y, sun.z} * 3.0;
    s.begin_frame(camera, sun);
    GIANT_CHECK_NEAR(s.depth_offset(camera), 3.0 / 40000.0, 1e-7); // 3 m nearer the sun
    // A tenth of a degree: kept as it was.
    const float a = 0.1f * k_pi / 180.0f;
    s.begin_frame(camera, normalize_or_zero(Vec3{0.0f, std::cos(0.785398f + a), std::sin(0.785398f + a)}));
    s.request(r.bits);
    GIANT_CHECK(s.plan(16).empty());
    // Half a degree: every page reads as missing until drawn again.
    const float b = 0.5f * k_pi / 180.0f;
    s.begin_frame(camera, normalize_or_zero(Vec3{0.0f, std::cos(0.785398f + b), std::sin(0.785398f + b)}));
    s.request(r.bits);
    GIANT_CHECK(!has(s.entry_at(0, camera), ShadowPages::k_drawn_bit));
    GIANT_CHECK(!s.plan(16).empty());
    // Past a quarter of the depth range from the anchor: a new anchor, pages drawn again.
    for (int f = 0; f < 3; ++f) {
        s.begin_frame(camera, normalize_or_zero(Vec3{0.0f, std::cos(0.785398f + b), std::sin(0.785398f + b)}));
        s.request(r.bits);
        s.plan(16);
    }
    const ShadowPages::Basis& basis = s.basis();
    const DVec3 far = camera - basis.z * 10001.0;
    Requests coarse(s);
    coarse.ask(s, 11, camera);
    s.request(coarse.bits);
    s.plan(16);
    GIANT_CHECK(has(s.entry_at(11, camera), ShadowPages::k_drawn_bit));
    s.begin_frame(far, normalize_or_zero(Vec3{0.0f, std::cos(0.785398f + b), std::sin(0.785398f + b)}));
    GIANT_CHECK_NEAR(s.depth_offset(far), 0.0, 1e-12);
    // The level 11 page still holds `far` (10 km on, along the light only): drawn again.
    GIANT_CHECK(s.entry_at(11, far) != ShadowPages::k_no_page);
    GIANT_CHECK(!has(s.entry_at(11, far), ShadowPages::k_drawn_bit));
    const std::vector<ShadowPages::Draw> again = s.plan(16);
    GIANT_CHECK(!again.empty() && has(s.entry_at(11, far), ShadowPages::k_drawn_bit));
}

GIANT_TEST("shadow pages: with cells, only cells whose version changed are compared") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    const ShadowPages::MeshLookup meshes = [&](MeshId id) { return id == 1 ? &cube : nullptr; };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 a{-5.5, 0.0, -5.5};
    const DVec3 b{5.5, 0.0, 5.5};
    std::vector<Instance> instances(2);
    instances[0].position = a;
    instances[1].position = b;
    instances[0].mesh = instances[1].mesh = 1;
    std::vector<CellRange> cells{{0, 1, 1}, {1, 1, 2}};
    Requests r(s);
    r.ask(s, 0, a);
    r.ask(s, 0, b);
    const auto settle = [&] {
        s.begin_frame(camera, k_up_sun);
        s.track(instances, cells, {}, 1, meshes);
        s.request(r.bits);
        return s.plan(16);
    };
    GIANT_CHECK(settle().size() == 2);
    GIANT_CHECK(settle().empty());
    // Moved without a new version: the cell promises nothing changed.
    instances[1].position = a;
    GIANT_CHECK(settle().empty());
    // A new version: compared, both places redrawn.
    cells[1].version = 3;
    GIANT_CHECK(settle().size() == 2);
    // Another layout: everything compared.
    instances[1].position = b;
    cells = {{0, 2, 4}};
    GIANT_CHECK(settle().size() == 2);
    GIANT_CHECK(settle().empty());
}

GIANT_TEST("shadow pages: with cells, one of many beginning or ending to cast is seen (eight are passed over at a time)") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    const ShadowPages::MeshLookup meshes = [&](MeshId id) { return id == 1 ? &cube : nullptr; };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 a{-5.5, 0.0, -5.5};
    const DVec3 b{5.5, 0.0, 5.5};
    std::vector<Instance> instances(24); // (three whole blocks of eight)
    for (Instance& in : instances) {
        in.position = a;
        in.mesh = 1;
    }
    instances[13].position = b;
    instances[23].position = b;
    std::vector<CellRange> cells{{0, 10, 1}, {10, 14, 2}};
    std::vector<u8> casts(instances.size(), 1);
    Requests r(s);
    r.ask(s, 0, a);
    r.ask(s, 0, b);
    const auto settle = [&] {
        s.begin_frame(camera, k_up_sun);
        s.track(instances, cells, casts, 1, meshes);
        s.request(r.bits);
        return s.plan(16);
    };
    GIANT_CHECK(settle().size() == 2);
    GIANT_CHECK(settle().empty());
    for (const usize i : {usize{13}, usize{23}}) {
        // It stops casting (left to the voxel world, say): b's page alone is drawn again.
        casts[i] = 0;
        std::vector<ShadowPages::Draw> drawn = settle();
        GIANT_CHECK(drawn.size() == 1 && has(s.entry_at(0, b), ShadowPages::k_drawn_bit));
        GIANT_CHECK(settle().empty());
        // And casts again.
        casts[i] = 1;
        drawn = settle();
        GIANT_CHECK(drawn.size() == 1);
        GIANT_CHECK(settle().empty());
    }
    // One moved in its cell (a new version): the page it left and the one it came to are drawn again.
    instances[5].position = b;
    cells[0].version = 3;
    GIANT_CHECK(settle().size() == 2);
    GIANT_CHECK(settle().empty());
}

GIANT_TEST("shadow pages: meshes coming and going redraw only the casters whose mesh bounds changed") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    geometry::ClusterMesh bigger = cube;
    bigger.bounds.radius *= 3.0f;
    const geometry::ClusterMesh* second = &cube; // what mesh 2 is now
    const ShadowPages::MeshLookup meshes = [&](MeshId id) {
        return id == 1 ? &cube : id == 2 ? second : nullptr;
    };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 a{-5.5, 0.0, -5.5};
    const DVec3 b{5.5, 0.0, 5.5};
    std::vector<Instance> instances(2);
    instances[0].position = a;
    instances[1].position = b;
    instances[0].mesh = 1;
    instances[1].mesh = 2;
    const std::vector<CellRange> cells{{0, 1, 1}, {1, 1, 2}};
    Requests r(s);
    r.ask(s, 0, a);
    r.ask(s, 0, b);
    u64 version = 1;
    const auto settle = [&] {
        s.begin_frame(camera, k_up_sun);
        s.track(instances, cells, {}, version, meshes);
        s.request(r.bits);
        return s.plan(16);
    };
    GIANT_CHECK(settle().size() == 2);
    GIANT_CHECK(settle().empty());
    // Other meshes added and removed (the table's version moves): nothing to redraw.
    for (int i = 0; i < 5; ++i) {
        ++version;
        GIANT_CHECK(settle().empty());
    }
    // Mesh 2's slot now holds a bigger mesh, its cell unchanged: its caster is redrawn.
    second = &bigger;
    ++version;
    const std::vector<ShadowPages::Draw> drawn = settle();
    GIANT_CHECK(!drawn.empty());
    GIANT_CHECK(has(s.entry_at(0, b), ShadowPages::k_drawn_bit));
    GIANT_CHECK(settle().empty());
    // Mesh 2 removed and its id taken by a mesh with the same bounds (a terrain tile made again
    // with other heights): told so, its caster is redrawn; untold, nothing is.
    geometry::ClusterMesh other = bigger;
    second = &other;
    ++version;
    GIANT_CHECK(settle().empty());
    s.forget_mesh(2);
    second = &bigger;
    ++version;
    GIANT_CHECK(!settle().empty());
    GIANT_CHECK(settle().empty());
    // Mesh 2 removed: the caster stops casting, its pages are redrawn.
    second = nullptr;
    ++version;
    GIANT_CHECK(!settle().empty());
    GIANT_CHECK(settle().empty());
}

GIANT_TEST("shadow pages: finer groups of a mesh coming to show redraw its pages on the levels that draw them") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    const ShadowPages::MeshLookup meshes = [&](MeshId id) { return id == 1 || id == 2 ? &cube : nullptr; };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 a{3.5, 0.0, 2.5};
    const DVec3 b{-3.5, 0.0, -2.5};
    std::vector<Instance> instances(2);
    instances[0].position = a;
    instances[0].mesh = 1;
    instances[1].position = b;
    instances[1].mesh = 2;
    instances[1].scale = {2.0f, 2.0f, 2.0f};
    std::vector<CellRange> cells{{0, 2, 1}};
    Requests r(s);
    for (u32 level = 0; level < s.levels(); ++level) {
        r.ask(s, level, a);
        r.ask(s, level, b);
    }
    const auto settle = [&] {
        s.begin_frame(camera, k_up_sun);
        s.track(instances, cells, {}, 1, meshes);
        s.request(r.bits);
        return s.plan(1024);
    };
    // The levels drawn, as a bit each, and whether any page drawn was under b's caster alone.
    const auto levels_of = [&](const std::vector<ShadowPages::Draw>& drawn) {
        u32 bits = 0;
        for (const ShadowPages::Draw& d : drawn) bits |= 1u << d.level;
        return bits;
    };
    GIANT_CHECK(!settle().empty());
    GIANT_CHECK(settle().empty());
    const float threshold = 2.0f;
    // The error a level's casters are drawn by: what stood in for a group with an error over it
    // is replaced there.
    const auto detail = [&](u32 level) {
        return double(threshold) * ShadowPages::detail_texel(s.texel_size(level), double(threshold));
    };
    GIANT_CHECK(s.levels() >= 4);
    // An error under the finest level's: nothing to redraw.
    s.finer(1, float(0.5 * detail(0)), threshold);
    GIANT_CHECK(settle().empty());
    // Between the third and fourth levels' (with any level alike in detail to the third): the
    // pages of mesh 1's caster on those levels only.
    u32 third = 2;
    while (third + 1 < s.levels() && detail(third + 1) <= detail(2)) ++third;
    GIANT_CHECK(third + 1 < s.levels());
    const double between = 0.5 * (detail(third) + detail(third + 1));
    s.finer(1, float(between), threshold);
    std::vector<ShadowPages::Draw> drawn = settle();
    GIANT_CHECK(!drawn.empty());
    GIANT_CHECK(levels_of(drawn) == (1u << (third + 1)) - 1u);
    for (const ShadowPages::Draw& d : drawn) {
        // (Pages under b only stay: b's mesh had no groups come.)
        const DVec3 l = s.to_light(b);
        const double size = s.page_size(d.level);
        const bool under_b = d.page_x == i32(std::floor(l.x / size)) && d.page_y == i32(std::floor(l.y / size));
        const DVec3 la = s.to_light(a);
        const bool under_a = d.page_x == i32(std::floor(la.x / size)) && d.page_y == i32(std::floor(la.y / size));
        GIANT_CHECK(!under_b || under_a);
    }
    GIANT_CHECK(settle().empty());
    // The same error for mesh 2, drawn twice as big: its error is twice as big in the world too.
    u32 doubled = 0;
    while (doubled < s.levels() && detail(doubled) <= 2.0 * between) ++doubled;
    s.finer(2, float(between), threshold);
    drawn = settle();
    GIANT_CHECK(levels_of(drawn) == (doubled >= 32 ? ~0u : (1u << doubled) - 1u));
    GIANT_CHECK(settle().empty());
    // A mesh's first groups (nothing finer stood in): every level.
    s.finer(1, geometry::k_terminal_error, threshold);
    GIANT_CHECK(levels_of(settle()) == (1u << s.levels()) - 1u);
    GIANT_CHECK(settle().empty());
    // Groups that showed when the pages were drawn, went and came back: pages drawn before they
    // went held them, and are kept.
    for (int i = 0; i < 5; ++i) GIANT_CHECK(settle().empty());
    s.finer(1, geometry::k_terminal_error, threshold, 3);
    GIANT_CHECK(settle().empty());
    s.finer(1, geometry::k_terminal_error, threshold, 100);
    GIANT_CHECK(!settle().empty());
    GIANT_CHECK(settle().empty());
    // A caster off the windows of the levels it would redraw: nothing (a far tree).
    instances[0].position = {3000.0, 0.0, 2.5};
    ++cells[0].version;
    settle();
    GIANT_CHECK(settle().empty());
    s.finer(1, float(between), threshold);
    GIANT_CHECK(settle().empty());
    GIANT_CHECK(s.changed_boxes().empty() && !s.changed_all());
    instances[0].position = a;
    ++cells[0].version;
    settle();
    while (!settle().empty()) {
    }
    // A mesh no caster uses, and bad numbers: nothing.
    s.finer(7, geometry::k_terminal_error, threshold);
    s.finer(1, -1.0f, threshold);
    s.finer(1, std::numeric_limits<float>::quiet_NaN(), threshold);
    s.finer(1, 1.0f, 0.0f);
    GIANT_CHECK(settle().empty());
}

GIANT_TEST("shadow pages: a mesh arriving for a caster that had none casts; bogus ids cost nothing") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    bool arrived = false;
    const ShadowPages::MeshLookup meshes = [&](MeshId id) { return id == 3 && arrived ? &cube : nullptr; };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 a{-5.5, 0.0, -5.5};
    std::vector<Instance> instances(2);
    instances[0].position = a;
    instances[0].mesh = 3;          // not loaded yet
    instances[1].mesh = 0xFFFFFFF0u; // never a real id
    const std::vector<CellRange> cells{{0, 2, 1}};
    Requests r(s);
    r.ask(s, 0, a);
    u64 version = 1;
    const auto settle = [&] {
        s.begin_frame(camera, k_up_sun);
        s.track(instances, cells, {}, version, meshes);
        s.request(r.bits);
        return s.plan(16);
    };
    GIANT_CHECK(settle().size() == 1); // drawn once, empty
    GIANT_CHECK(settle().empty());
    // Mesh 3 arrives, the cell as it was: its caster is redrawn.
    arrived = true;
    ++version;
    GIANT_CHECK(!settle().empty());
    GIANT_CHECK(settle().empty());
}

GIANT_TEST("shadow pages: pages dirtied every frame and drawn in turn wait but are not behind; a backlog is") {
    ShadowPages s;
    const DVec3 camera{0.0, 2.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    Requests r(s);
    for (int i = 0; i < 3; ++i) r.ask(s, 0, DVec3{-6.5 + 4.0 * i, 0.0, 0.5});
    s.request(r.bits);
    (void)s.plan(16);
    GIANT_CHECK(s.stats().behind == 0);
    // Moving things over all three each frame, one drawn a frame: each in turn, every third frame.
    for (int f = 0; f < 100; ++f) {
        s.begin_frame(camera, k_up_sun);
        s.invalidate(DVec3{-8.0, -50.0, 0.0}, DVec3{4.0, 50.0, 1.0});
        s.request(r.bits);
        GIANT_CHECK(s.plan(1).size() == 1);
        GIANT_CHECK(s.stats().waiting == 2 && s.stats().behind == 0);
    }
    // Never drawn: behind at once.
    Requests more(s);
    for (int i = 0; i < 3; ++i) more.ask(s, 0, DVec3{-6.5 + 4.0 * i, 0.0, 0.5});
    more.ask(s, 2, camera);
    more.ask(s, 3, camera);
    s.begin_frame(camera, k_up_sun);
    s.request(more.bits);
    (void)s.plan(1);
    GIANT_CHECK(s.stats().behind == 1);
    s.begin_frame(camera, k_up_sun);
    s.request(more.bits);
    (void)s.plan(16);
    GIANT_CHECK(s.stats().waiting == 0 && s.stats().behind == 0);
    // Dirty and not drawn for longer than k_behind_frames: behind.
    s.begin_frame(camera, k_up_sun);
    s.invalidate_all();
    for (u64 f = 0; f < ShadowPages::k_behind_frames + 2; ++f) {
        s.begin_frame(camera, k_up_sun);
        s.request(more.bits);
    }
    GIANT_CHECK(s.plan(1).size() == 1);
    GIANT_CHECK(s.stats().waiting == 4 && s.stats().behind == 4);
}

GIANT_TEST("shadow pages: dirty 30 frames is not behind, 31 is; pages the sway pass draws are neither") {
    ShadowPages s;
    const DVec3 camera{0.0, 2.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    Requests r(s);
    for (int i = 0; i < 4; ++i) r.ask(s, 0, DVec3{-6.5 + 4.0 * i, 0.0, 0.5});
    s.request(r.bits);
    (void)s.plan(16);
    const DVec3 lo{-8.0, -50.0, 0.0};
    const DVec3 hi{8.0, 50.0, 1.0};
    s.begin_frame(camera, k_up_sun); // frame F: all four dirty
    s.invalidate(lo, hi);
    s.request(r.bits);
    for (u64 f = 0; f < ShadowPages::k_behind_frames; ++f) { // to F + 30, not drawn
        s.begin_frame(camera, k_up_sun);
        s.request(r.bits);
    }
    GIANT_CHECK(s.plan(1).size() == 1);
    GIANT_CHECK(s.stats().waiting == 3 && s.stats().behind == 0);
    s.begin_frame(camera, k_up_sun); // F + 31
    s.request(r.bits);
    GIANT_CHECK(s.plan(1).size() == 1);
    GIANT_CHECK(s.stats().waiting == 2 && s.stats().behind == 2);
    // Swaying over the two left: the sway pass draws them, so neither waits.
    s.begin_frame(camera, k_up_sun);
    s.sway(lo, hi, 0.1f);
    s.request(r.bits);
    (void)s.plan(1, 8);
    GIANT_CHECK(s.stats().waiting == 0 && s.stats().behind == 0);
}

// The cover pages (ShadowDesc::cover). Shading's requests come back two or
// three frames after a pixel is first seen, and a sun step keeps only the
// pages asked for lately: without cover, ground that comes into view just
// after a step has no page on any level and reads lit (the near shadows
// blinking off for a frame or two when the camera turns under a running
// clock).
GIANT_TEST("shadow pages: without cover, ground first seen after a sun step has no page on any level") {
    ShadowPages s;
    const DVec3 camera{100.0, 2.0, -40.0};
    const DVec3 seen{103.0, 0.0, -40.0};   // on screen all along
    const DVec3 behind{94.0, 0.0, -45.0};  // comes into view after the step
    Vec3 sun{0.2f, 0.9f, 0.1f};
    for (u32 frame = 0; frame < 4; ++frame) {
        s.begin_frame(camera, sun);
        Requests r(s);
        r.ask(s, 0, seen);
        r.ask(s, 1, seen);
        s.request(r.bits);
        s.plan(64, 0);
    }
    // The sun steps (more than a quarter of a degree).
    sun = Vec3{0.2f, 0.9f, 0.11f};
    s.begin_frame(camera, sun);
    s.plan(64, 0);
    bool any = false;
    for (u32 level = 0; level < s.levels(); ++level) {
        any = any || has(s.entry_at(level, behind), ShadowPages::k_drawn_bit) ||
              has(s.previous_entry_at(level, behind), ShadowPages::k_drawn_bit);
    }
    GIANT_CHECK(!any);
}

GIANT_TEST("shadow pages: cover keeps coarse pages about the camera, drawn, unasked") {
    ShadowDesc desc;
    desc.cover = true;
    ShadowPages s(desc);
    const DVec3 camera{100.0, 2.0, -40.0};
    const Vec3 sun{0.2f, 0.9f, 0.1f};
    s.begin_frame(camera, sun);
    GIANT_CHECK(s.stats().resident == 27);
    GIANT_CHECK(s.plan(64, 0).size() == 27);
    // Every point within 16 m of the camera across the light has a drawn page on the finest cover level,
    // within 64 m on the next, within 256 m on the coarsest.
    const double reach[3] = {16.0, 64.0, 256.0};
    for (u32 k = 0; k < 3; ++k) {
        const u32 level = ShadowPages::k_cover_levels[k];
        for (const double dx : {-0.99, 0.0, 0.99}) {
            for (const double dz : {-0.99, 0.0, 0.99}) {
                const DVec3 light = s.to_light(camera) + DVec3{dx * reach[k], dz * reach[k], 0.0};
                const ShadowPages::Basis& b = s.basis();
                const DVec3 world = b.x * light.x + b.y * light.y + b.z * light.z;
                GIANT_CHECK(has(s.entry_at(level, world), ShadowPages::k_drawn_bit));
            }
        }
    }
    // Nothing more to draw, and nothing more asked for, frame after frame.
    for (u32 frame = 0; frame < 40; ++frame) {
        s.begin_frame(camera, sun);
        GIANT_CHECK(s.plan(64, 0).empty());
    }
    GIANT_CHECK(s.stats().resident == 27);
    // They follow the camera: 40 m on, the pages about it are there (and those left behind stay until room is needed).
    const DVec3 on = camera + DVec3{40.0, 0.0, 0.0};
    s.begin_frame(on, sun);
    s.plan(64, 0);
    GIANT_CHECK(has(s.entry_at(ShadowPages::k_cover_levels[0], on + DVec3{10.0, 0.0, 10.0}), ShadowPages::k_drawn_bit));
}

GIANT_TEST("shadow pages: with cover, ground first seen after a sun step has a page at once, and through the step") {
    ShadowDesc desc;
    desc.cover = true;
    ShadowPages s(desc);
    const DVec3 camera{100.0, 2.0, -40.0};
    const DVec3 seen{103.0, 0.0, -40.0};
    const DVec3 behind{94.0, 0.0, -45.0};
    Vec3 sun{0.2f, 0.9f, 0.1f};
    // (Longer than pages stay "used lately" without being asked for: the cover pages still are.)
    for (u32 frame = 0; frame < 50; ++frame) {
        s.begin_frame(camera, sun);
        Requests r(s);
        r.ask(s, 0, seen);
        r.ask(s, 1, seen);
        s.request(r.bits);
        s.plan(64, 0);
    }
    const u32 cover = ShadowPages::k_cover_levels[0];
    GIANT_CHECK(has(s.entry_at(cover, behind), ShadowPages::k_drawn_bit));
    sun = Vec3{0.2f, 0.9f, 0.11f};
    s.begin_frame(camera, sun);
    // The step's own frame, before anything of the new view is drawn: the previous view's cover page stands in.
    GIANT_CHECK(has(s.previous_entry_at(cover, behind), ShadowPages::k_drawn_bit));
    GIANT_CHECK(s.entry_at(cover, behind) != ShadowPages::k_no_page); // (asked for again at once)
    s.plan(64, 0);
    GIANT_CHECK(has(s.entry_at(cover, behind), ShadowPages::k_drawn_bit));
    // A change under it (a walker) draws it again though nothing on screen asks for it: not at once (what moves
    // about the camera all the time would draw three levels every frame), after k_cover_frames.
    for (u32 frame = 0; frame < 40; ++frame) {
        s.begin_frame(camera, sun);
        s.plan(64, 0);
    }
    u32 draws = 0;
    u32 first_draw = 0;
    for (u32 frame = 1; frame <= 2 * ShadowPages::k_cover_frames; ++frame) {
        s.invalidate(behind - DVec3{0.5, 0.0, 0.5}, behind + DVec3{0.5, 2.0, 0.5}); // (every frame)
        s.begin_frame(camera, sun);
        for (const ShadowPages::Draw& d : s.plan(64, 32)) {
            if (d.level == cover) {
                ++draws;
                first_draw = first_draw == 0 ? frame : first_draw;
            }
        }
        GIANT_CHECK(has(s.entry_at(cover, behind), ShadowPages::k_drawn_bit)); // (shown meanwhile, as it was)
    }
    GIANT_CHECK(draws == 2);
    GIANT_CHECK(first_draw >= ShadowPages::k_cover_frames);
    // What sways over it does not draw it again (the sway budget is for pages on screen).
    for (u32 frame = 0; frame < 40; ++frame) {
        s.begin_frame(camera, sun);
        s.sway(behind - DVec3{2.0, 0.0, 2.0}, behind + DVec3{2.0, 6.0, 2.0}, 0.6f);
        GIANT_CHECK(s.plan(64, 32).empty());
    }
    // Asked for by shading, it is drawn again at once like any page.
    s.invalidate(behind - DVec3{0.5, 0.0, 0.5}, behind + DVec3{0.5, 2.0, 0.5});
    s.begin_frame(camera, sun);
    Requests r(s);
    r.ask(s, cover, behind);
    s.request(r.bits);
    bool again = false;
    for (const ShadowPages::Draw& d : s.plan(64, 0)) {
        again = again || d.level == cover;
    }
    GIANT_CHECK(again);
}

GIANT_TEST("shadow pages: cover pages are not given up when the pool is full, and take only free room") {
    ShadowDesc desc;
    desc.cover = true;
    desc.pool_pages = 32;
    ShadowPages s(desc);
    const DVec3 camera{0.5, 2.0, 0.5};
    const Vec3 sun = k_up_sun;
    s.begin_frame(camera, sun);
    s.plan(64, 0);
    GIANT_CHECK(s.stats().resident == 27);
    // Shading asks for more pages than are left, frame after frame, in turn.
    for (u32 frame = 0; frame < 20; ++frame) {
        s.begin_frame(camera, sun);
        Requests r(s);
        for (u32 k = 0; k < 8; ++k) {
            r.ask(s, 0, camera + DVec3{double((frame * 3 + k) % 14) - 6.5, 0.0, double(k) - 3.5});
        }
        s.request(r.bits);
        s.plan(64, 0);
        GIANT_CHECK(s.stats().resident == 32);
        for (const u32 level : ShadowPages::k_cover_levels) {
            GIANT_CHECK(has(s.entry_at(level, camera), ShadowPages::k_drawn_bit));
            GIANT_CHECK(has(s.entry_at(level, camera + DVec3{s.page_size(level) * 0.9, 0.0, 0.0}), ShadowPages::k_drawn_bit));
        }
    }
    // A full pool of pages shading asked for this very frame: the cover pages about a new place wait for
    // free room, take no page of shading's, and are not counted missing.
    const DVec3 on = camera + DVec3{40.0, 0.0, 0.0};
    s.begin_frame(on, sun);
    Requests r(s);
    s.request(r.bits);
    GIANT_CHECK(s.stats().missing == 0);
    GIANT_CHECK(s.stats().resident == 32);
}

GIANT_TEST("shadow pages: with cover and no requests back for a while, a sun step still keeps every drawn page") {
    ShadowDesc desc;
    desc.cover = true;
    ShadowPages s(desc);
    const DVec3 camera{100.0, 2.0, -40.0};
    Vec3 sun{0.2f, 0.9f, 0.1f};
    const DVec3 spots[4] = {{101.0, 0.0, -40.0}, {103.0, 0.0, -41.0}, {99.0, 0.0, -37.0}, {104.0, 0.0, -44.0}};
    s.begin_frame(camera, sun);
    Requests r(s);
    for (const DVec3& p : spots) {
        r.ask(s, 0, p);
    }
    s.request(r.bits);
    s.plan(64, 0);
    // The readbacks held up for longer than "lately": the cover pages, marked every frame, are not requests.
    for (u32 frame = 0; frame < 40; ++frame) {
        s.begin_frame(camera, sun);
        s.plan(64, 0);
    }
    sun = Vec3{0.2f, 0.9f, 0.11f};
    s.begin_frame(camera, sun);
    for (const DVec3& p : spots) {
        GIANT_CHECK(has(s.previous_entry_at(0, p), ShadowPages::k_drawn_bit));
    }
}

GIANT_TEST("shadow pages: the levels the soft edges read together draw their casters by one error at most") {
    // Level 0's texel is 16 m / 2048; the search level's 0.25 m.
    const double fine = 16.0 / 2048.0;
    for (const double error : {1.0, 2.0}) {
        // Fine levels go by their own texels (no more detail than before).
        GIANT_CHECK_NEAR(ShadowPages::detail_texel(fine, error), fine, 1e-12);
        // Up to the search level none is off by more than k_caster_error...
        for (double texel = fine; texel < 0.26; texel *= 2.0) {
            GIANT_CHECK(ShadowPages::detail_texel(texel, error) * error <= ShadowPages::k_caster_error + 1e-12);
            GIANT_CHECK(ShadowPages::detail_texel(texel, error) <= texel);
        }
        GIANT_CHECK_NEAR(ShadowPages::detail_texel(0.25, error) * error, ShadowPages::k_caster_error, 1e-12);
        // ...and the coarser ones are as they were.
        GIANT_CHECK_NEAR(ShadowPages::detail_texel(0.5, error), 0.5, 1e-12);
        GIANT_CHECK_NEAR(ShadowPages::detail_texel(32.0, error), 32.0, 1e-12);
    }
    // A search level whose texel is not a power of two of a metre's (under twice k_soft_texel).
    GIANT_CHECK_NEAR(ShadowPages::detail_texel(0.32, 1.0), ShadowPages::k_caster_error, 1e-12);
    // No number, no change.
    GIANT_CHECK_NEAR(ShadowPages::detail_texel(0.25, 0.0), 0.25, 1e-12);
}

GIANT_TEST("shadow pages: pages a giant's move dirtied are drawn past the budget, finest levels first") {
    ShadowPages s;
    const DVec3 camera{0.0, 2.0, 0.0};
    s.begin_frame(camera, k_up_sun);
    const DVec3 a{-3.5, 0.0, -3.5};
    const DVec3 b{3.5, 0.0, 3.5};
    const DVec3 tall{0.1, 50.0, 0.1};
    Requests r(s);
    for (u32 level : {0u, 2u, 6u}) {
        r.ask(s, level, a);
        r.ask(s, level, b);
    }
    // Never drawn pages are not hers to draw past the budget (they go first
    // in it, coarse ones first).
    s.request(r.bits);
    s.invalidate(a - tall, a + tall, 0, 3, true);
    GIANT_CHECK(s.plan(1, 0, 8).size() == 1 && s.stats().giant == 0);
    s.begin_frame(camera, k_up_sun);
    s.request(r.bits);
    s.plan(64);
    GIANT_CHECK(s.stats().waiting == 0);
    // b's pages dirty a frame before hers: the budget takes b's first (the
    // longest dirty, the coarse one), and only hers go past it, finest
    // first.
    s.begin_frame(camera, k_up_sun);
    s.invalidate(b - tall, b + tall, 0, 3);
    s.request(r.bits);
    s.plan(0, 0, 0); // one page: b's level 2
    GIANT_CHECK(has(s.entry_at(2, b), ShadowPages::k_draw_bit));
    s.begin_frame(camera, k_up_sun);
    s.invalidate(a - tall, a + tall, 0, 3, true);
    s.request(r.bits);
    std::vector<ShadowPages::Draw> draws = s.plan(1, 0, 1);
    GIANT_CHECK(draws.size() == 2);
    GIANT_CHECK(s.stats().giant == 1 && s.stats().drawn == 2 && s.stats().waiting == 1);
    GIANT_CHECK(has(s.entry_at(0, b), ShadowPages::k_draw_bit)); // the budget's
    GIANT_CHECK(has(s.entry_at(0, a), ShadowPages::k_draw_bit)); // hers, the finest
    GIANT_CHECK(!has(s.entry_at(2, a), ShadowPages::k_draw_bit));
    // The budget takes her waiting page (the longest dirty); past it, of a
    // large giant budget, only her new one: b's wait.
    s.begin_frame(camera, k_up_sun);
    s.invalidate(b - tall, b + tall, 0, 3);
    s.invalidate(a - tall, a + tall, 0, 1, true);
    s.request(r.bits);
    s.plan(1, 0, 100);
    GIANT_CHECK(s.stats().giant == 1 && s.stats().waiting == 2);
    GIANT_CHECK(has(s.entry_at(2, a), ShadowPages::k_draw_bit) && has(s.entry_at(0, a), ShadowPages::k_draw_bit));
    GIANT_CHECK(!has(s.entry_at(0, b), ShadowPages::k_draw_bit) && !has(s.entry_at(2, b), ShadowPages::k_draw_bit));
    // A page dirtied by her and by something else is hers.
    s.begin_frame(camera, k_up_sun);
    s.invalidate(a - tall, a + tall, 0, 1);
    s.invalidate(a - tall, a + tall, 0, 1, true);
    s.request(r.bits);
    s.plan(1, 0, 8);
    GIANT_CHECK(s.stats().giant == 1 && s.stats().waiting == 1 && has(s.entry_at(0, a), ShadowPages::k_draw_bit));
    // Without a giant budget (the default) her pages wait like any other.
    s.begin_frame(camera, k_up_sun);
    s.request(r.bits);
    s.plan(64);
    s.begin_frame(camera, k_up_sun);
    s.invalidate(a - tall, a + tall, 0, 3, true);
    s.request(r.bits);
    GIANT_CHECK(s.plan(1).size() == 1 && s.stats().giant == 0 && s.stats().waiting == 1);
    // Her move long past (shading stopped asking): no longer hers.
    for (int f = 0; f < 40; ++f) {
        s.begin_frame(camera, k_up_sun);
        s.plan(0, 0, 0);
    }
    s.begin_frame(camera, k_up_sun);
    s.invalidate(b - tall, b + tall, 0, 1);
    s.request(r.bits);
    s.plan(1, 0, 8);
    GIANT_CHECK(s.stats().giant == 0);
}

GIANT_TEST("shadow pages: a caster given a mesh that stands for its removed one has no page drawn again") {
    const geometry::ClusterMesh cube = geometry::build_clusters(geometry::make_cube());
    const ShadowPages::MeshLookup meshes = [&](MeshId id) { return id >= 1 && id <= 5 ? &cube : nullptr; };
    ShadowPages s;
    const DVec3 camera{0.0, 0.0, 0.0};
    const DVec3 a{-5.5, 0.0, -5.5};
    const DVec3 b{5.5, 0.0, 5.5};
    std::vector<Instance> instances(2);
    instances[0].position = a;
    instances[1].position = b;
    instances[0].mesh = 1;
    instances[1].mesh = 2;
    std::vector<CellRange> cells{{0, 1, 1}, {1, 1, 2}};
    Requests r(s);
    r.ask(s, 0, a);
    r.ask(s, 0, b);
    u64 version = 1;
    const auto settle = [&] {
        s.begin_frame(camera, k_up_sun);
        s.track(instances, cells, {}, version, meshes);
        s.request(r.bits);
        return s.plan(16);
    };
    GIANT_CHECK(settle().size() == 2);
    GIANT_CHECK(settle().empty());
    // Another mesh on the caster: its pages are drawn again.
    instances[1].mesh = 3;
    ++version;
    ++cells[1].version; // (its cell's instances changed)
    GIANT_CHECK(!settle().empty());
    GIANT_CHECK(settle().empty());
    // One that stands for the removed one (Renderer::replace_mesh: the same surface): none is.
    s.stands_for(4, 3);
    s.forget_mesh(3);
    instances[1].mesh = 4;
    ++version;
    ++cells[1].version; // (its cell's instances changed)
    GIANT_CHECK(settle().empty());
    // Twice before the caster is seen again.
    s.stands_for(5, 4);
    s.forget_mesh(4);
    s.stands_for(2, 5);
    s.forget_mesh(5);
    instances[1].mesh = 2;
    ++version;
    ++cells[1].version; // (its cell's instances changed)
    GIANT_CHECK(settle().empty());
    // The word given, but the caster moved too: drawn again where it was and where it is.
    s.stands_for(3, 2);
    instances[1].mesh = 3;
    instances[1].position = {5.5, 0.0, 3.5};
    ++version;
    ++cells[1].version; // (its cell's instances changed)
    GIANT_CHECK(!settle().empty());
}
