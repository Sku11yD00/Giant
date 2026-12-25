// Nav links drawn in the viewport (nav_link_view.h, set_nav_view): each link's way as lines in
// window points where project_to_window puts its points, arrow heads, ticks and names; cut at
// the camera, bounded by distance and count; and nothing wrong whatever the camera and the links.
#include "../src/editor_commands.h"
#include "../src/nav_link_view.h"
#include "../src/nav_state.h"
#include "../src/viewport_pick.h"

#include "giant_test.h"

#include "giant/core/text_files.h"
#include "giant/world/scene.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <random>
#include <string>
#include <vector>

using namespace giant;
using namespace giant::editor;
using ai::Json;

namespace {

struct Fixture {
    NavState nav{nullptr, nullptr, nullptr};
    ai::CommandRegistry commands;
    EditorState state;
    std::vector<NavLinkLine> lines;
    std::vector<NavLinkLabel> labels;
    NavLinkScratch way;
    float width = 1280.0f, height = 720.0f;
    Fixture() {
        state.nav = &nav;
        register_scene_commands(commands, state);
        register_nav_commands(commands, state);
        state.camera.position = {0.0, 2.0, 10.0};
        state.camera.yaw_degrees = 0.0f; // looks down -z
        state.camera.pitch_degrees = 0.0f;
    }
    ai::CommandResult run(const char* name, const Json& args = Json::object()) { return commands.execute(name, args, {}); }
    void look() { nav_link_lines(state.scene, state.camera, width, height, state.nav_view, lines, labels, way); }
    world::NavLink& link(const char* name, const DVec3& from, const DVec3& to, world::NavLinkKind kind = world::NavLinkKind::jump) {
        world::NavLink l;
        l.name = name;
        l.from = from;
        l.to = to;
        l.kind = kind;
        state.scene.nav_links.push_back(l);
        return state.scene.nav_links.back();
    }
    // Whether a line runs between the two world points' places in the window (either way round).
    bool has(const DVec3& a, const DVec3& b, u32 colour = 0) const {
        const auto pa = project_to_window(state.camera, a, width, height), pb = project_to_window(state.camera, b, width, height);
        if (!pa || !pb) return false;
        const auto near = [](float x, float y, const WindowPoint& p) { return std::fabs(x - p.x) < 0.05f && std::fabs(y - p.y) < 0.05f; };
        return std::any_of(lines.begin(), lines.end(), [&](const NavLinkLine& l) {
            return (colour == 0 || l.colour == colour) &&
                   ((near(l.x0, l.y0, *pa) && near(l.x1, l.y1, *pb)) || (near(l.x0, l.y0, *pb) && near(l.x1, l.y1, *pa)));
        });
    }
};

} // namespace

GIANT_TEST("nav link view: a climb is a line, a drop a step off and a fall, a jump the arc walkers hop; heads where they land, ticks at the ends, names near") {
    Fixture f;
    const DVec3 a{-2.0, 0.0, 0.0}, b{2.0, 0.0, 0.0};
    f.link("ladder", a, b, world::NavLinkKind::climb);
    f.look();
    const u32 blue = nav_link_colour(f.state.scene.nav_links[0]);
    // The line, a head at `to` (two strokes), a tick at each end: five lines, and its name at the middle.
    GIANT_CHECK(f.lines.size() == 5 && f.has(a, b, blue) && f.has(a, a + DVec3(0.0, 0.5, 0.0)) && f.has(b, b + DVec3(0.0, 0.5, 0.0)));
    GIANT_CHECK(f.state.nav_view.drawn == 1 && f.state.nav_view.lines == 5 && f.labels.size() == 1 && f.labels[0].link == 0);
    const auto to = project_to_window(f.state.camera, b, f.width, f.height), middle = project_to_window(f.state.camera, {0.0, 0.0, 0.0}, f.width, f.height);
    GIANT_CHECK(std::fabs(f.labels[0].x - middle->x) < 0.05f && std::fabs(f.labels[0].y - middle->y) < 0.05f);
    // The head's strokes start where it lands and lie back along the line, 9 points long, one each side.
    int heads = 0;
    float side = 0.0f;
    for (const NavLinkLine& l : f.lines) {
        if (std::fabs(l.x0 - to->x) > 0.05f || std::fabs(l.y0 - to->y) > 0.05f || std::fabs(l.y1 - l.y0) < 1.0f || l.x1 > l.x0 + 1.0f) continue;
        if (std::fabs(l.x1 - l.x0) < 1.0f) continue; // (the tick: straight up)
        ++heads;
        GIANT_CHECK(std::fabs((l.x0 - l.x1) - k_nav_link_head) < 0.01f && std::fabs(std::fabs(l.y1 - l.y0) - 0.45f * k_nav_link_head) < 0.01f);
        side += l.y1 - l.y0;
    }
    GIANT_CHECK(heads == 2 && std::fabs(side) < 0.01f);
    // Both ways: a head at each end.
    f.state.scene.nav_links[0].both_ways = true;
    f.look();
    GIANT_CHECK(f.lines.size() == 7);

    // A drop down a ledge: out level, then down. Taken up (its `to` the higher): straight.
    f.state.scene.nav_links.clear();
    const DVec3 top{-2.0, 3.0, 0.0}, foot{2.0, 0.0, 0.0};
    world::NavLink& drop = f.link("ledge", top, foot, world::NavLinkKind::drop);
    f.look();
    GIANT_CHECK(f.lines.size() == 6 && f.has(top, {2.0, 3.0, 0.0}) && f.has({2.0, 3.0, 0.0}, foot) && !f.has(top, foot));
    GIANT_CHECK(f.lines[0].colour == nav_link_colour(drop) && nav_link_colour(drop) != blue);
    std::swap(drop.from, drop.to);
    f.look();
    GIANT_CHECK(f.lines.size() == 5 && f.has(top, foot));

    // A jump: twelve pieces of the arc walkers hop (a quarter of its run high, 0.3 to 2.5 m), through its top at the middle.
    f.state.scene.nav_links.clear();
    world::NavLink& jump = f.link("gap", a, b);
    f.look();
    GIANT_CHECK(f.lines.size() == k_nav_link_arc_pieces + 4 && f.has({-1.0 / 3.0, 1.0 - 1.0 / 36.0, 0.0}, {0.0, 1.0, 0.0}) && !f.has(a, b));
    std::vector<DVec3> way;
    nav_link_way(jump, way);
    GIANT_CHECK(way.size() == k_nav_link_arc_pieces + 1 && way.front() == a && way.back() == b && std::fabs(way[6].y - 1.0) < 1e-9);
    jump.to = {62.0, 0.0, 0.0}; // (64 m: as high as a hop goes)
    nav_link_way(jump, way);
    GIANT_CHECK(std::fabs(way[6].y - 2.5) < 1e-9);
    jump.to = {-1.0, 0.0, 0.0}; // (a metre: 0.3 m)
    nav_link_way(jump, way);
    GIANT_CHECK(std::fabs(way[6].y - 0.3) < 1e-9);
    // Switched off: grey, whatever its kind.
    jump.enabled = false;
    world::NavLink other = jump;
    other.kind = world::NavLinkKind::climb;
    GIANT_CHECK(nav_link_colour(jump) == nav_link_colour(other));
    other.enabled = jump.enabled = true;
    GIANT_CHECK(nav_link_colour(jump) != nav_link_colour(other));
}

GIANT_TEST("nav link view: lines are cut at the camera, links behind it or beyond the distance are not drawn, at most max_links; set_nav_view and get_nav_view") {
    Fixture f;
    // One through the camera's own place, along its view: only the part ahead, both ends in the window's reach.
    f.link("through", {0.0, 2.0, 30.0}, {0.5, 2.0, -30.0}, world::NavLinkKind::climb);
    f.look();
    GIANT_CHECK(f.state.nav_view.drawn == 1 && !f.lines.empty());
    for (const NavLinkLine& l : f.lines) {
        GIANT_CHECK(std::isfinite(l.x0) && std::isfinite(l.y0) && std::isfinite(l.x1) && std::isfinite(l.y1));
        GIANT_CHECK(std::fabs(l.x0) <= 16.0f * f.width && std::fabs(l.x1) <= 16.0f * f.width && std::fabs(l.y0) <= 16.0f * f.width && std::fabs(l.y1) <= 16.0f * f.width);
    }
    // All behind the camera: nothing, and not counted.
    f.state.scene.nav_links.clear();
    f.link("behind", {-2.0, 0.0, 20.0}, {2.0, 0.0, 20.0});
    f.look();
    GIANT_CHECK(f.lines.empty() && f.labels.empty() && f.state.nav_view.drawn == 0 && f.state.nav_view.lines == 0);
    // Ahead but off to the side of the window: nothing either.
    f.state.scene.nav_links[0].from = {200.0, 0.0, 0.0};
    f.state.scene.nav_links[0].to = {204.0, 0.0, 0.0};
    f.state.nav_view.distance = 1000.0f;
    f.look();
    GIANT_CHECK(f.lines.empty() && f.state.nav_view.drawn == 0);

    // A row of links ahead, every 20 m: those within the distance, fading over its last third; names within 40 m only.
    f.state.scene.nav_links.clear();
    for (int k = 0; k < 20; ++k) f.link(("row " + std::to_string(k)).c_str(), {-2.0, 0.0, -10.0 - 20.0 * k}, {2.0, 0.0, -10.0 - 20.0 * k}, world::NavLinkKind::climb);
    ai::CommandResult r = f.run("set_nav_view", {{"distance", 150.0}});
    GIANT_CHECK(r.ok && r.value["links"] == true && r.value["distance"] == 150.0 && r.value["max_links"] == 512);
    f.look();
    // (Middles 20, 40 ... m ahead and 2 m below the camera: seven within 150; the nearest named, the next a hand's width past 40 m.)
    GIANT_CHECK(f.state.nav_view.drawn == 7 && f.lines.size() == 35 && f.labels.size() == 1);
    const u32 full = nav_link_colour(f.state.scene.nav_links[0]);
    GIANT_CHECK(f.lines[0].colour == full && (f.lines[34].colour >> 24) < (full >> 24) && (f.lines[34].colour & 0xFFFFFFu) == (full & 0xFFFFFFu));
    GIANT_CHECK((f.lines[34].colour >> 24) >= (full >> 24) / 4); // (never fainter than a quarter)
    r = f.run("get_nav_view");
    GIANT_CHECK(r.ok && r.value["drawn"] == 7 && r.value["lines"] == 35);
    // At most max_links; none with it at 0 or links off; fields left out stay.
    GIANT_CHECK(f.run("set_nav_view", {{"max_links", 3}}).value["distance"] == 150.0);
    f.look();
    GIANT_CHECK(f.state.nav_view.drawn == 3 && f.lines.size() == 15);
    GIANT_CHECK(f.run("set_nav_view", {{"max_links", 0}}).ok);
    f.look();
    GIANT_CHECK(f.lines.empty() && f.state.nav_view.drawn == 0);
    GIANT_CHECK(f.run("set_nav_view", {{"max_links", 4096}, {"links", false}}).value["links"] == false);
    f.look();
    GIANT_CHECK(f.lines.empty() && f.labels.empty() && f.state.nav_view.drawn == 0);
    GIANT_CHECK(f.run("set_nav_view", {{"links", true}, {"distance", 5000.0}}).ok);
    f.look();
    GIANT_CHECK(f.state.nav_view.drawn == 20);
    // Out of range or of the wrong kind: refused, nothing changed. No window: nothing drawn.
    GIANT_CHECK(!f.run("set_nav_view", {{"distance", 0.5}}).ok && !f.run("set_nav_view", {{"distance", 5001.0}}).ok);
    GIANT_CHECK(!f.run("set_nav_view", {{"max_links", 4097}}).ok && !f.run("set_nav_view", {{"links", 1}}).ok && !f.run("set_nav_view", {{"colour", "red"}}).ok);
    GIANT_CHECK(f.run("get_nav_view").value["distance"] == 5000.0);
    f.width = 0.0f;
    f.look();
    GIANT_CHECK(f.lines.empty() && f.state.nav_view.drawn == 0);
}

// GIANT_NAV_VIEW_SEED: other links and cameras (the three below are always run).
GIANT_TEST("nav link view stress: 4,096 links of every kind seen from cameras anywhere, inside links, 50,000 km out, with wild settings: every line finite and in reach, counts true, nothing made anew") {
    std::vector<u32> seeds = {4242, 7, 19};
    if (const std::string more = giant::environment_path("GIANT_NAV_VIEW_SEED").string(); !more.empty()) {
        seeds = {static_cast<u32>(std::strtoul(more.c_str(), nullptr, 10))};
    }
    double worst = 0.0, sum = 0.0;
    u64 looks = 0, lines_all = 0, most_lines = 0;
    for (const u32 seed : seeds) {
        Fixture f;
        std::mt19937 rng(seed);
        const auto unit = [&] { return static_cast<double>(rng() % 100001) / 100000.0; };
        const auto pick = [&](int n) { return static_cast<int>(rng() % static_cast<u32>(n)); };
        // A world placed far out one time in three (rule: big worlds), links over a square 600 m a side.
        const DVec3 origin = seed % 3 == 0 ? DVec3{5.0e7, 0.0, -5.0e7} : DVec3{};
        for (int k = 0; k < 4096; ++k) {
            world::NavLink l;
            l.name = "link " + std::to_string(k);
            l.from = origin + DVec3{unit() * 600.0, unit() * 30.0, unit() * 600.0};
            const double angle = unit() * 6.283, run = 1.0 + unit() * 63.0;
            l.to = l.from + DVec3{std::cos(angle) * run, (unit() - 0.5) * 40.0, std::sin(angle) * run};
            l.kind = static_cast<world::NavLinkKind>(pick(3));
            l.both_ways = pick(2) == 0;
            l.enabled = pick(5) != 0;
            GIANT_CHECK(world::nav_link_problem(l).empty());
            f.state.scene.nav_links.push_back(std::move(l));
        }
        // (Room for the most there can be, as the viewport's lists come to have after a frame of it.)
        f.look();
        const usize room_lines = std::max<usize>(f.lines.capacity(), 4096 * (k_nav_link_arc_pieces + 6));
        f.lines.reserve(room_lines);
        f.labels.reserve(4096);
        f.way.way.reserve(k_nav_link_arc_pieces + 1);
        f.way.seen.reserve(k_nav_link_arc_pieces + 1);
        const NavLinkLine* lines_at = f.lines.data();
        const NavLinkLabel* labels_at = f.labels.data();
        const DVec3* way_at = f.way.way.data();
        const Vec3* seen_at = f.way.seen.data();
        for (int look = 0; look < 400; ++look) {
            NavLinkView& v = f.state.nav_view;
            v.links = pick(20) != 0;
            v.distance = pick(10) == 0 ? (pick(2) == 0 ? -5.0f : 1.0e9f) : 1.0f + static_cast<float>(unit()) * 800.0f;
            if (pick(40) == 0) v.distance = std::nanf("");
            v.max_links = pick(8) == 0 ? static_cast<u32>(pick(40)) : (pick(8) == 0 ? 1000000u : 4096u);
            EditorCamera& c = f.state.camera;
            switch (pick(6)) {
            case 0: { // on a link's own point, looking along it (lines through the eye)
                const world::NavLink& l = f.state.scene.nav_links[static_cast<usize>(pick(4096))];
                c.position = pick(2) == 0 ? l.from : (l.from + l.to) * 0.5;
                break;
            }
            case 1: c.position = origin + DVec3{300.0, 1.0e6 * unit(), 300.0}; break; // far above
            default: c.position = origin + DVec3{unit() * 700.0 - 50.0, unit() * 60.0 - 10.0, unit() * 700.0 - 50.0}; break;
            }
            c.yaw_degrees = static_cast<float>(unit() * 720.0 - 360.0);
            c.pitch_degrees = static_cast<float>(unit() * 178.0 - 89.0);
            c.vertical_fov_degrees = pick(12) == 0 ? (pick(2) == 0 ? 1.0f : 170.0f) : 30.0f + static_cast<float>(unit()) * 90.0f;
            f.width = pick(15) == 0 ? 1.0f : 320.0f + static_cast<float>(pick(3520));
            f.height = pick(15) == 0 ? 1.0f : 200.0f + static_cast<float>(pick(1960));
            const auto t0 = std::chrono::steady_clock::now();
            f.look();
            const double took = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count();
            worst = std::max(worst, took);
            sum += took;
            ++looks;
            lines_all += f.lines.size();
            most_lines = std::max<u64>(most_lines, f.lines.size());
            // Counts true and bounded; nothing with it off; every line finite, touching the window, within reach of it.
            GIANT_CHECK(v.lines == f.lines.size() && v.drawn <= std::min<u32>(v.max_links, 4096) && f.labels.size() <= v.drawn);
            GIANT_CHECK(f.lines.size() <= static_cast<usize>(v.drawn) * (k_nav_link_arc_pieces + 6) && (v.drawn == 0) == f.lines.empty());
            if (!v.links || v.max_links == 0) GIANT_CHECK(f.lines.empty());
            const float most = 16.0f * std::max(f.width, f.height) + 1.0f;
            bool fine = true;
            for (const NavLinkLine& l : f.lines) {
                fine = fine && std::isfinite(l.x0) && std::isfinite(l.y0) && std::isfinite(l.x1) && std::isfinite(l.y1);
                fine = fine && std::fabs(l.x0) <= most && std::fabs(l.y0) <= most && std::fabs(l.x1) <= most && std::fabs(l.y1) <= most;
                fine = fine && (l.colour >> 24) != 0;
            }
            for (const NavLinkLabel& l : f.labels) {
                fine = fine && l.link < 4096 && l.x >= 0.0f && l.x <= f.width && l.y >= 0.0f && l.y <= f.height;
                // (Named only near.)
                const world::NavLink& link = f.state.scene.nav_links[l.link];
                fine = fine && length((link.from + link.to) * 0.5 - c.position) <= static_cast<double>(k_nav_link_label_metres) + 1e-6;
            }
            GIANT_CHECK(fine);
            // The lists stay where they are: nothing made anew however much is drawn.
            GIANT_CHECK(f.lines.data() == lines_at && f.labels.data() == labels_at && f.way.way.data() == way_at && f.way.seen.data() == seen_at);
        }
    }
    {
        // As the editor has it by default (150 m, 512 at most), in the middle of 4,096 links.
        Fixture f;
        std::mt19937 rng(1);
        for (int k = 0; k < 4096; ++k) {
            const double x = static_cast<double>(rng() % 6000) * 0.1, z = static_cast<double>(rng() % 6000) * 0.1;
            f.link(("l" + std::to_string(k)).c_str(), {x, 0.0, z}, {x + 3.0, 0.0, z + 1.0}, static_cast<world::NavLinkKind>(k % 3));
        }
        f.state.camera.position = {300.0, 2.0, 300.0};
        f.look();
        const auto t0 = std::chrono::steady_clock::now();
        for (int k = 0; k < 200; ++k) {
            f.state.camera.yaw_degrees = static_cast<float>(k) * 1.8f;
            f.look();
        }
        const double each = std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - t0).count() / 200.0;
        std::printf("    by default among 4,096 links: %.1f us a frame, %u links in %u lines\n", each, f.state.nav_view.drawn, f.state.nav_view.lines);
        GIANT_CHECK(f.state.nav_view.drawn > 20 && f.state.nav_view.drawn <= 512);
    }
    std::printf("    %llu looks at 4,096 links: %.1f us mean, %.1f us worst; %.0f lines a look, %llu at most\n",
                static_cast<unsigned long long>(looks), sum / static_cast<double>(std::max<u64>(looks, 1)), worst,
                static_cast<double>(lines_all) / static_cast<double>(std::max<u64>(looks, 1)), static_cast<unsigned long long>(most_lines));
    GIANT_CHECK(most_lines > 2000); // (looks that do draw most of them are among those tried)
}
