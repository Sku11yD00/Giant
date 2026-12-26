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

constexpr float k_margin = 16.0f; // window points past the window's edge a line is kept to (its width, a head)

// The piece of a..b ahead of the camera and within the window (and k_margin round it), as a line
// in window points along the very line a..b makes there; false: none of it shows. `a_whole` and
// `b_whole`: that end is the point itself, not where the line was cut.
bool cut(const Window& w, Vec3 a, Vec3 b, NavLinkLine& out, bool& a_whole, bool& b_whole) {
    a_whole = b_whole = true;
    const float da = -a.z - k_near, db = -b.z - k_near;
    if (da < 0.0f && db < 0.0f) return false;
    if (da < 0.0f) {
        a = a + (b - a) * (da / (da - db));
        a_whole = false;
    } else if (db < 0.0f) {
        b = b + (a - b) * (db / (db - da));
        b_whole = false;
    }
    float x0 = 0.0f, y0 = 0.0f, x1 = 0.0f, y1 = 0.0f;
    w.put(a, x0, y0);
    w.put(b, x1, y1);
    if (!std::isfinite(x0) || !std::isfinite(y0) || !std::isfinite(x1) || !std::isfinite(y1)) return false;
    // Cut to the window (Liang and Barsky): t0..t1 of the way from the first point to the second.
    const float dx = x1 - x0, dy = y1 - y0;
    float t0 = 0.0f, t1 = 1.0f;
    const auto side = [&](float p, float q) { // p t <= q
        if (p == 0.0f) return q >= 0.0f;
        const float t = q / p;
        if (p < 0.0f) {
            if (t > t1) return false;
            t0 = std::max(t0, t);
        } else {
            if (t < t0) return false;
            t1 = std::min(t1, t);
        }
        return true;
    };
    if (!side(-dx, x0 + k_margin) || !side(dx, w.width + k_margin - x0) || !side(-dy, y0 + k_margin) ||
        !side(dy, w.height + k_margin - y0)) {
        return false;
    }
    a_whole = a_whole && t0 == 0.0f;
    b_whole = b_whole && t1 == 1.0f;
    out.x0 = x0 + dx * t0;
    out.y0 = y0 + dy * t0;
    out.x1 = x0 + dx * t1;
    out.y1 = y0 + dy * t1;
    return std::isfinite(out.x0) && std::isfinite(out.y0) && std::isfinite(out.x1) && std::isfinite(out.y1);
}

u32 faded(u32 colour, float strength) {
    const u32 alpha = static_cast<u32>(std::clamp(strength, 0.0f, 1.0f) * static_cast<float>(colour >> 24) + 0.5f);
    return (colour & 0x00FFFFFFu) | (alpha << 24);
}

// An arrow head at the window point (tx, ty), pointing the way (dx, dy) runs (any length over a point's).
void head(float tx, float ty, float dx, float dy, u32 colour, std::vector<NavLinkLine>& lines) {
    const float length = std::hypot(dx, dy);
    if (!(length > 0.5f)) return; // (seen end on: no way to point)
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
    if (link.kind == world::NavLinkKind::climb) {
        out.push_back(link.from);
        out.push_back(link.to);
    } else if (link.kind == world::NavLinkKind::drop && link.to.y < link.from.y) {
        // Off the edge at a walk, falling as things fall (WalkerState::crossing_point).
        for (u32 k = 0; k <= k_nav_link_arc_pieces; ++k) {
            const double t = static_cast<double>(k) / static_cast<double>(k_nav_link_arc_pieces);
            DVec3 p = link.from + (link.to - link.from) * t;
            p.y = link.from.y + (link.to.y - link.from.y) * t * t;
            out.push_back(p);
        }
    } else if (link.kind == world::NavLinkKind::drop) {
        out.push_back(link.from); // (a drop that rises is climbed: straight)
        out.push_back(link.to);
    } else {
        // (As walkers hop it: WalkerState's arc, a quarter of the run high, 0.3 to 2.5 m.)
        const double run = std::hypot(link.to.x - link.from.x, link.to.z - link.from.z);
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
        // (As far as its nearest end or its middle: one stood at the foot of a long link sees it.)
        const double away = std::min({length(middle - camera.position), length(link.from - camera.position), length(link.to - camera.position)});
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
        const usize n = way.size();
        NavLinkLine line;
        line.colour = colour;
        bool a_whole = false, b_whole = false;
        bool from_shown = false, to_shown = false; // the very ends, in the window
        float from_x = 0.0f, from_y = 0.0f, to_x = 0.0f, to_y = 0.0f;
        float from_dx = 0.0f, from_dy = 0.0f, to_dx = 0.0f, to_dy = 0.0f;
        for (usize k = 0; k + 1 < n; ++k) {
            if (!cut(w, scratch.seen[k], scratch.seen[k + 1], line, a_whole, b_whole)) continue;
            lines.push_back(line);
            if (k == 0 && a_whole) {
                from_shown = true;
                from_x = line.x0;
                from_y = line.y0;
                from_dx = line.x0 - line.x1;
                from_dy = line.y0 - line.y1;
            }
            if (k + 2 == n && b_whole) {
                to_shown = true;
                to_x = line.x1;
                to_y = line.y1;
                to_dx = line.x1 - line.x0;
                to_dy = line.y1 - line.y0;
            }
        }
        // A head where it lands (and where it sets off, taken both ways), pointing as the last
        // quarter of its way runs (a far arc's last piece is under a point long).
        const usize back = std::max<usize>(1, n / 4);
        // (`dx`, `dy`: the way its own piece runs there, for when that quarter is behind the camera.)
        const auto point_from = [&](usize at, float tx, float ty, float dx, float dy) {
            const Vec3& p = scratch.seen[at];
            float px = 0.0f, py = 0.0f;
            if (-p.z > k_near) w.put(p, px, py);
            if (-p.z > k_near && std::isfinite(px) && std::isfinite(py) && std::hypot(tx - px, ty - py) > 0.5f) {
                head(tx, ty, tx - px, ty - py, colour, lines);
            } else {
                head(tx, ty, dx, dy, colour, lines);
            }
        };
        if (to_shown) point_from(n - 1 - back, to_x, to_y, to_dx, to_dy);
        if (link.both_ways && from_shown) point_from(back, from_x, from_y, from_dx, from_dy);
        // A tick at each end: half a metre up from where one stands.
        if (cut(w, scratch.seen.front(), seen(v, camera.position, link.from + DVec3(0.0, 0.5, 0.0)), line, a_whole, b_whole)) lines.push_back(line);
        if (cut(w, scratch.seen.back(), seen(v, camera.position, link.to + DVec3(0.0, 0.5, 0.0)), line, a_whole, b_whole)) lines.push_back(line);
        if (lines.size() == before) continue; // (none of it in the window)
        ++view.drawn;
        if (away <= static_cast<double>(k_nav_link_label_metres)) {
            // (The middle of its way: the top of an arc, the corner of a drop, half way up a ladder.)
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
