#include "nav_link_view.h"

#include "viewport_pick.h"

#include <algorithm>
#include <cmath>

namespace giant::editor {

namespace {

constexpr float k_near = 0.05f; // metres ahead of the camera a line is cut at

// A world point in the camera's own space (-z ahead).
Vec3 seen(const render::View& view, const DVec3& camera, const DVec3& point) {
    return rotate(conjugate(view.orientation), to_camera_relative(point, camera));
}

struct Window {
    float width = 0.0f, height = 0.0f, tan_half = 1.0f;
    void put(const Vec3& v, float& x, float& y) const {
        const float nx = v.x / (-v.z) / (tan_half * (width / height));
        const float ny = v.y / (-v.z) / tan_half;
        x = (nx + 1.0f) * 0.5f * width;
        y = (1.0f - ny) * 0.5f * height;
    }
};

// The piece of a..b ahead of the camera as a line in the window; false: all behind it, or off the window.
bool cut(const Window& w, Vec3 a, Vec3 b, NavLinkLine& out) {
    const float da = -a.z - k_near, db = -b.z - k_near;
    if (da < 0.0f && db < 0.0f) return false;
    if (da < 0.0f) a = a + (b - a) * (da / (da - db));
    else if (db < 0.0f) b = b + (a - b) * (db / (db - da));
    w.put(a, out.x0, out.y0);
    w.put(b, out.x1, out.y1);
    if (!std::isfinite(out.x0) || !std::isfinite(out.y0) || !std::isfinite(out.x1) || !std::isfinite(out.y1)) return false;
    // (Wholly off one side of the window: not handed on.)
    if (std::max(out.x0, out.x1) < 0.0f || std::min(out.x0, out.x1) > w.width) return false;
    if (std::max(out.y0, out.y1) < 0.0f || std::min(out.y0, out.y1) > w.height) return false;
    // (One end far off the window, a line through the camera's side: kept within what a draw list takes well.)
    const float most = 16.0f * std::max(w.width, w.height);
    out.x0 = std::clamp(out.x0, -most, most);
    out.y0 = std::clamp(out.y0, -most, most);
    out.x1 = std::clamp(out.x1, -most, most);
    out.y1 = std::clamp(out.y1, -most, most);
    return true;
}

u32 faded(u32 colour, float strength) {
    const u32 alpha = static_cast<u32>(std::clamp(strength, 0.0f, 1.0f) * static_cast<float>(colour >> 24) + 0.5f);
    return (colour & 0x00FFFFFFu) | (alpha << 24);
}

// An arrow head at the window point (x, y) of a line coming from (fx, fy).
void head(const NavLinkLine& last, bool at_start, u32 colour, std::vector<NavLinkLine>& lines) {
    const float tx = at_start ? last.x0 : last.x1, ty = at_start ? last.y0 : last.y1;
    float dx = at_start ? last.x0 - last.x1 : last.x1 - last.x0, dy = at_start ? last.y0 - last.y1 : last.y1 - last.y0;
    const float length = std::hypot(dx, dy);
    if (!(length > 1.0f)) return; // (seen end on: no direction to point)
    dx /= length;
    dy /= length;
    const float back = k_nav_link_head, side = 0.45f * k_nav_link_head;
    lines.push_back({tx, ty, tx - back * dx - side * dy, ty - back * dy + side * dx, colour});
    lines.push_back({tx, ty, tx - back * dx + side * dy, ty - back * dy - side * dx, colour});
}

} // namespace

u32 nav_link_colour(const world::NavLink& link) {
    if (!link.enabled) return 0xC0909090u;
    switch (link.kind) {
    case world::NavLinkKind::jump: return 0xF030D8FFu;  // yellow
    case world::NavLinkKind::drop: return 0xF03090FFu;  // orange
    case world::NavLinkKind::climb: return 0xF0FFD040u; // sky blue
    }
    return 0xF0FFFFFFu;
}

void nav_link_way(const world::NavLink& link, std::vector<DVec3>& out) {
    out.clear();
    const double run = std::hypot(link.to.x - link.from.x, link.to.z - link.from.z);
    if (link.kind == world::NavLinkKind::climb) {
        out.push_back(link.from);
        out.push_back(link.to);
    } else if (link.kind == world::NavLinkKind::drop) {
        // A step off, then the fall (upwards it is climbed: straight).
        out.push_back(link.from);
        if (link.to.y < link.from.y) out.push_back({link.to.x, link.from.y, link.to.z});
        out.push_back(link.to);
    } else {
        // (As walkers hop it: WalkerState's arc, a quarter of the run high, 0.3 to 2.5 m.)
        const double arc = std::clamp(0.25 * run, 0.3, 2.5);
        for (u32 k = 0; k <= k_nav_link_arc_pieces; ++k) {
            const double t = static_cast<double>(k) / static_cast<double>(k_nav_link_arc_pieces);
            DVec3 p = link.from + (link.to - link.from) * t;
            p.y += 4.0 * arc * t * (1.0 - t);
            out.push_back(p);
        }
    }
}

void nav_link_lines(const world::Scene& scene, const EditorCamera& camera, float width, float height, NavLinkView& view,
                    std::vector<NavLinkLine>& lines, std::vector<NavLinkLabel>& labels, NavLinkScratch& scratch) {
    lines.clear();
    labels.clear();
    view.drawn = 0;
    view.lines = 0;
    if (!view.links || scene.nav_links.empty() || !(width > 0.0f) || !(height > 0.0f)) return;
    const render::View v = to_view(camera);
    Window w;
    w.width = width;
    w.height = height;
    w.tan_half = std::tan(v.vertical_fov_degrees * 0.5f * 3.14159265358979f / 180.0f);
    if (!(w.tan_half > 0.0f) || !std::isfinite(w.tan_half)) return;
    const double reach = static_cast<double>(std::clamp(view.distance, 1.0f, NavLinkView::k_max_distance));
    const u32 most = std::min(view.max_links, NavLinkView::k_max_links);
    for (usize i = 0; i < scene.nav_links.size() && view.drawn < most; ++i) {
        const world::NavLink& link = scene.nav_links[i];
        const DVec3 middle = (link.from + link.to) * 0.5;
        const double away = length(middle - camera.position);
        if (!(away <= reach)) continue;
        // Full strength up close, fading over the last third of the reach.
        const float strength = static_cast<float>(std::clamp((reach - away) / (reach / 3.0), 0.25, 1.0));
        const u32 colour = faded(nav_link_colour(link), strength);
        // (All of it behind the camera: passed over before its way is worked out.)
        const Vec3 centre = seen(v, camera.position, middle);
        const float half = 0.5f * static_cast<float>(length(link.to - link.from)) + 2.5f; // (its ends, and an arc's top)
        if (-centre.z < -half) continue;
        const usize before = lines.size();
        std::vector<DVec3>& way = scratch.way;
        nav_link_way(link, way);
        scratch.seen.clear();
        for (const DVec3& p : way) scratch.seen.push_back(seen(v, camera.position, p));
        NavLinkLine line;
        line.colour = colour;
        bool first_shown = false, last_shown = false;
        NavLinkLine first_line, last_line;
        for (usize k = 0; k + 1 < way.size(); ++k) {
            if (!cut(w, scratch.seen[k], scratch.seen[k + 1], line)) continue;
            lines.push_back(line);
            if (k == 0) {
                first_shown = true;
                first_line = line;
            }
            if (k + 2 == way.size()) {
                last_shown = true;
                last_line = line;
            }
        }
        // Where it lands (and where it sets off, taken both ways).
        if (last_shown) head(last_line, false, colour, lines);
        if (link.both_ways && first_shown) head(first_line, true, colour, lines);
        // A tick at each end: half a metre up from where one stands.
        if (cut(w, scratch.seen.front(), seen(v, camera.position, link.from + DVec3(0.0, 0.5, 0.0)), line)) lines.push_back(line);
        if (cut(w, scratch.seen.back(), seen(v, camera.position, link.to + DVec3(0.0, 0.5, 0.0)), line)) lines.push_back(line);
        if (lines.size() == before) continue; // (none of it in the window)
        ++view.drawn;
        if (away <= static_cast<double>(k_nav_link_label_metres)) {
            // (The middle of its way: the top of an arc, the corner of a drop, half way up a ladder.)
            const usize n = scratch.seen.size();
            const Vec3 at = n % 2 == 1 ? scratch.seen[n / 2] : (scratch.seen[n / 2 - 1] + scratch.seen[n / 2]) * 0.5f;
            if (-at.z > k_near) {
                NavLinkLabel label;
                w.put(at, label.x, label.y);
                label.link = static_cast<u32>(i);
                label.colour = colour;
                if (label.x >= 0.0f && label.x <= width && label.y >= 0.0f && label.y <= height) labels.push_back(label);
            }
        }
    }
    view.lines = static_cast<u32>(lines.size());
}

} // namespace giant::editor
