#include "roof_shape.h"

#include "bent_mesh.h"
#include "mesh_library.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>

namespace giant::editor {

namespace {

constexpr usize k_along = world::k_roof_shape_along, k_across = world::k_roof_shape_across;
constexpr double k_band = 0.2;          // of a storey: how much of the walls' top goes with the roof
constexpr double k_cell = 0.5;          // metres: how finely a piece is bent
constexpr double k_least_move = 0.0006; // metres: less is none

double dot2(const DVec3& a, const DVec3& b) { return a.x * b.x + a.z * b.z; }
double smooth(double t) {
    t = std::clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// The map between its points: a cubic B-spline, so a dab is a smooth hump, never a point.
double spline(std::span<const float> shape, double along, double across) {
    const auto weights = [](double at, usize n, std::array<usize, 4>& index, std::array<double, 4>& w) {
        const double x = std::clamp(at, 0.0, 1.0) * static_cast<double>(n - 1);
        const auto cell = std::min(static_cast<usize>(x), n - 2);
        const double t = x - static_cast<double>(cell), s = 1.0 - t;
        w = {s * s * s / 6.0, (3.0 * t * t * t - 6.0 * t * t + 4.0) / 6.0, (3.0 * s * s * s - 6.0 * s * s + 4.0) / 6.0, t * t * t / 6.0};
        for (usize i = 0; i < 4; ++i) index[i] = static_cast<usize>(std::clamp(static_cast<i64>(cell) + static_cast<i64>(i) - 1, i64{0}, static_cast<i64>(n) - 1));
    };
    std::array<usize, 4> ia{}, ic{};
    std::array<double, 4> wa{}, wc{};
    weights(along, k_along, ia, wa);
    weights(across, k_across, ic, wc);
    double out = 0.0;
    for (usize c = 0; c < 4; ++c) {
        for (usize a = 0; a < 4; ++a) out += wa[a] * wc[c] * static_cast<double>(shape[ic[c] * k_along + ia[a]]);
    }
    return out;
}

} // namespace

RoofField::RoofField(const RoofFrame& frame, float sag, std::span<const i16> shape) : m_frame(frame), m_sag(static_cast<double>(sag)) {
    if (!frame.there()) return;
    if (shape.size() == k_along * k_across && std::any_of(shape.begin(), shape.end(), [](i16 v) { return v != 0; })) {
        m_shape.reserve(shape.size());
        for (const i16 v : shape) m_shape.push_back(static_cast<float>(v) * 0.001f);
    }
    m_flat = m_shape.empty() && std::abs(m_sag) < 1e-4;
}

double RoofField::over_top(const DVec3& p, double& uu, double& vv) const {
    const DVec3 d = p - m_frame.corner;
    uu = dot2(d, m_frame.u);
    vv = dot2(d, m_frame.v);
    double in = std::min(vv, m_frame.span - vv);
    if (m_frame.hip) in = std::min({in, uu, m_frame.length - uu});
    return m_frame.lift + in * m_frame.climb;
}

double RoofField::surface(const DVec3& p) const {
    double uu = 0.0, vv = 0.0;
    return m_frame.top + over_top(p, uu, vv);
}

void RoofField::place(const DVec3& p, double& along, double& across) const {
    double uu = 0.0, vv = 0.0;
    (void)over_top(p, uu, vv);
    along = std::clamp((uu + m_frame.ends) / (m_frame.length + 2.0 * m_frame.ends), 0.0, 1.0);
    across = std::clamp((vv + m_frame.eaves) / (m_frame.span + 2.0 * m_frame.eaves), 0.0, 1.0);
}

double RoofField::roof(const DVec3& p) const {
    if (m_flat) return 0.0;
    double uu = 0.0, vv = 0.0;
    const double over = over_top(p, uu, vv);
    double out = 0.0;
    if (m_sag != 0.0) {
        // The ridge hangs between its ends, and each slope a little between ridge and eave.
        const double x = std::clamp(uu / m_frame.length, 0.0, 1.0), s = std::clamp(std::min(vv, m_frame.span - vv) / (m_frame.span * 0.5), 0.0, 1.0);
        out -= m_sag * 4.0 * x * (1.0 - x) * (smooth(s) + 0.35 * std::sin(3.14159265358979323846 * s) * s);
    }
    if (!m_shape.empty()) {
        double along = 0.0, across = 0.0;
        place(p, along, across);
        out += spline(m_shape, along, across);
    }
    // (Never down through what it stands on, whose own top goes down with it: nearly as much of it as follows, no more.)
    const double band = k_band * m_frame.storey;
    const double most = std::min(0.8 * std::max(over, std::max(m_frame.lift, 0.05)) + 0.5 * band, std::max(0.0, over - m_frame.lift) + 0.9 * band);
    return std::clamp(out, -most, 20.0);
}

double RoofField::covering(const DVec3& p) const {
    if (m_flat) return 0.0;
    double uu = 0.0, vv = 0.0;
    const double over = over_top(p, uu, vv);
    // Straight out from the slope it lies on, never past that slope's top.
    const double off = std::clamp(p.y - m_frame.top - over, -1.0, 1.0) * m_frame.climb / (1.0 + m_frame.climb * m_frame.climb);
    const double to_v = std::min(vv, m_frame.span - vv), to_u = m_frame.hip ? std::min(uu, m_frame.length - uu) : to_v + 1.0;
    if (to_v <= to_u) return roof(p + m_frame.v * (vv <= m_frame.span * 0.5 ? std::min(off, m_frame.span * 0.5 - to_v) : -std::min(off, m_frame.span * 0.5 - to_v)));
    const double most = std::min(m_frame.length, m_frame.span) * 0.5 - to_u;
    return roof(p + m_frame.u * (uu <= m_frame.length * 0.5 ? std::min(off, std::max(most, 0.0)) : -std::min(off, std::max(most, 0.0))));
}

DVec3 RoofField::at(double along, double across) const {
    DVec3 p = m_frame.corner + m_frame.u * (along * (m_frame.length + 2.0 * m_frame.ends) - m_frame.ends) + m_frame.v * (across * (m_frame.span + 2.0 * m_frame.eaves) - m_frame.eaves);
    p.y = surface(p) + roof(p);
    return p;
}

std::optional<DVec3> RoofField::hit(const DVec3& from, const DVec3& dir) const {
    if (!m_frame.there()) return std::nullopt;
    // Only the stretch of it over the roof, and no higher than the roof can be.
    const DVec3 d = from - m_frame.corner;
    double first = 0.0, last = 1e9;
    const auto between = [&](double at, double way, double lo, double hi) {
        if (std::abs(way) < 1e-12) {
            if (at < lo || at > hi) last = -1.0;
            return;
        }
        const double a = (lo - at) / way, b = (hi - at) / way;
        first = std::max(first, std::min(a, b));
        last = std::min(last, std::max(a, b));
    };
    between(dot2(d, m_frame.u), dot2(dir, m_frame.u), -m_frame.ends, m_frame.length + m_frame.ends);
    between(dot2(d, m_frame.v), dot2(dir, m_frame.v), -m_frame.eaves, m_frame.span + m_frame.eaves);
    const double low = m_frame.top + std::min(0.0, m_frame.lift - m_frame.eaves * m_frame.climb) - 1.0;
    between(from.y, dir.y, low - 10.0, m_frame.top + m_frame.lift + m_frame.span * 0.5 * m_frame.climb + 21.0);
    if (first >= last) return std::nullopt;
    const auto over = [&](double t) {
        const DVec3 p = from + dir * t;
        return p.y - surface(p) - roof(p);
    };
    constexpr int k_steps = 160;
    double before = first;
    const bool above = over(first) > 0.0;
    for (int i = 1; i <= k_steps; ++i) {
        double t = first + (last - first) * i / k_steps;
        if ((over(t) > 0.0) == above) {
            before = t;
            continue;
        }
        for (int k = 0; k < 24; ++k) {
            const double middle = (before + t) * 0.5;
            ((over(middle) > 0.0) == above ? before : t) = middle;
        }
        return from + dir * t;
    }
    return std::nullopt;
}

double RoofField::wall(const DVec3& p) const {
    if (m_flat) return 0.0;
    const double band = m_frame.storey * k_band;
    const double up = p.y - (m_frame.top - band);
    if (up <= 0.0) return 0.0;
    double uu = 0.0, vv = 0.0;
    const double over = over_top(p, uu, vv);
    // The walls' tops: along the eaves as the roof there, and straight across between those at the ends.
    // (A hip roof's end walls have eaves over them too: as the roof there, all the way.)
    const DVec3 on = m_frame.corner + m_frame.u * uu;
    const double t = std::clamp(vv / m_frame.span, 0.0, 1.0);
    const double walls = m_frame.hip ? roof(p) : roof(on) * (1.0 - t) + roof(on + m_frame.v * m_frame.span) * t;
    if (p.y <= m_frame.top) return walls * up / band;
    return walls + (roof(p) - walls) * (p.y - m_frame.top) / std::max(over, 0.05);
}

bool made_alike(const world::Kit& there, world::Kit like) {
    if (there.pieces.size() != like.pieces.size()) return false;
    world::Kit had = there;
    had.other_cuts = like.other_cuts = {};
    had.in_turn = like.in_turn;
    had.cuts = like.cuts;
    for (usize i = 0; i < like.pieces.size(); ++i) {
        like.pieces[i].transform = had.pieces[i].transform;
        like.pieces[i].hull = had.pieces[i].hull;
    }
    return had == like;
}

std::string numbered_by(const std::string& name, const char* mark, std::string_view of) {
    u64 h = 1469598103934665603ull;
    for (const char c : of) h = (h ^ static_cast<unsigned char>(c)) * 1099511628211ull;
    h ^= h >> 29;
    char digits[16];
    std::snprintf(digits, sizeof digits, "%012llx", static_cast<unsigned long long>(h & 0xffffffffffffull));
    const usize most = world::k_max_name_bytes - std::string_view(mark).size() - 12;
    usize keep = std::min(name.size(), most);
    while (keep > 0 && keep < name.size() && (static_cast<unsigned char>(name[keep]) & 0xC0u) == 0x80u) --keep; // (no letter cut in two)
    return name.substr(0, keep) + mark + digits;
}

bool sawn_kit(const std::string& kit) {
    return kit.size() >= 19 && std::string_view(kit).substr(kit.size() - 18, 6) == " sawn " && kit.find_first_not_of("0123456789abcdef", kit.size() - 12) == std::string::npos;
}

bool made_for_a_roof(const std::string& kit, std::string* base) {
    std::string name = kit;
    bool any = false;
    for (;;) {
        if (name.size() < 19) break;
        const std::string_view tail = std::string_view(name).substr(name.size() - 18);
        if (!(tail.starts_with(" bent ") || tail.starts_with(" laid ") || tail.starts_with(" sawn ")) || tail.find_first_not_of("0123456789abcdef", 6) != std::string_view::npos) break;
        name.resize(name.size() - 18);
        any = true;
    }
    if (any && base != nullptr) *base = name;
    return any;
}

std::optional<world::Kit> bend_kit(const world::Kit& kit, const DVec3& at, const Quat& turn, const RoofField& field, bool wall,
                                   const std::function<bool(const std::string&, Vec3&, Vec3&)>& box_of) {
    if (field.flat() || kit.pieces.empty()) return std::nullopt;
    const Quat back = conjugate(turn);
    const Vec3 up = rotate(back, Vec3{0.0f, 1.0f, 0.0f}); // in the kit's frame
    const auto in_world = [&](const DVec3& p) {
        const Vec3 o = rotate(turn, Vec3{static_cast<float>(p.x), static_cast<float>(p.y), static_cast<float>(p.z)});
        return at + DVec3{static_cast<double>(o.x), static_cast<double>(o.y), static_cast<double>(o.z)};
    };
    const auto of_piece = [](const world::KitPiece& p, const Vec3& m) {
        const Vec3& s = p.transform.scale;
        const Vec3 o = rotate(p.transform.rotation, Vec3{m.x * s.x, m.y * s.y, m.z * s.z});
        return p.transform.position + DVec3{static_cast<double>(o.x), static_cast<double>(o.y), static_cast<double>(o.z)};
    };
    const auto move = [&](const DVec3& world) { return wall ? field.wall(world) : field.covering(world); };
    const auto box = [&](const world::KitPiece& p, Vec3& lo, Vec3& hi) {
        if (p.shape == world::Shape::cube) {
            lo = {-0.5f, -0.5f, -0.5f};
            hi = {0.5f, 0.5f, 0.5f};
            return true;
        }
        // (Its hull first: that is in the kit, the mesh may or may not be loaded, and the same kit must always be bent alike.)
        if (p.hull.empty()) return p.shape == world::Shape::mesh && box_of(p.mesh, lo, hi);
        lo = hi = p.hull.front();
        for (const Vec3& h : p.hull) {
            lo = {std::min(lo.x, h.x), std::min(lo.y, h.y), std::min(lo.z, h.z)};
            hi = {std::max(hi.x, h.x), std::max(hi.y, h.y), std::max(hi.z, h.z)};
        }
        return true;
    };
    bool any = false;
    // Moved as it is, by its middle's height, and tipped as the roof is there.
    const auto moved = [&](world::KitPiece p) {
        Vec3 lo{}, hi{};
        const DVec3 middle = box(p, lo, hi) ? of_piece(p, (lo + hi) * 0.5f) : p.transform.position;
        const DVec3 there = in_world(middle);
        const double d = move(there);
        Quat tip{0.0f, 0.0f, 0.0f, 1.0f};
        if (!wall) {
            constexpr double k_step = 0.15;
            const auto run = [&](const DVec3& by, bool moved_too) {
                const DVec3 a = there + by, c = there - by;
                return (field.surface(a) - field.surface(c) + (moved_too ? field.roof(a) - field.roof(c) : 0.0)) / (2.0 * k_step);
            };
            const auto normal = [&](bool moved_too) {
                return normalize_or_zero(Vec3{static_cast<float>(-run({k_step, 0.0, 0.0}, moved_too)), 1.0f, static_cast<float>(-run({0.0, 0.0, k_step}, moved_too))});
            };
            const Vec3 was = normal(false), now = normal(true);
            const Vec3 about = cross(was, now);
            tip = normalize(Quat{about.x, about.y, about.z, 1.0f + dot(was, now)});
        }
        if (std::abs(d) < k_least_move && std::abs(tip.w) > 0.9999999f) return p;
        any = true;
        const Quat in_kit = normalize(back * tip * turn);
        const DVec3 off = p.transform.position - middle;
        const Vec3 o = rotate(in_kit, Vec3{static_cast<float>(off.x), static_cast<float>(off.y), static_cast<float>(off.z)});
        p.transform.position = middle + DVec3{static_cast<double>(up.x), static_cast<double>(up.y), static_cast<double>(up.z)} * d +
                               DVec3{static_cast<double>(o.x), static_cast<double>(o.y), static_cast<double>(o.z)};
        p.transform.rotation = normalize(in_kit * p.transform.rotation);
        return p;
    };
    // Bent: its mesh by a name of its own. None: it is not moved at all; `known` false: it cannot be.
    // (All of it over the walls' tops: a gable.)
    const bool gable_like = at.y > field.frame().top - 0.05;
    const auto bent = [&](const world::KitPiece& had, bool& known) -> std::optional<world::KitPiece> {
        world::KitPiece p = had;
        if (p.shape == world::Shape::cube) {
            // (A cube is a box of its size: one is bent where it is drawn that size.)
            const Vec3 size = p.transform.scale;
            p.mesh = MeshLibrary::box_path(size);
            const std::optional<Vec3> made = MeshLibrary::box_size(p.mesh);
            known = made && made->x > 0.0f && made->y > 0.0f && made->z > 0.0f;
            if (!known) return std::nullopt;
            p.shape = world::Shape::mesh;
            p.transform.scale = {size.x / made->x, size.y / made->y, size.z / made->z};
            for (int i = 0; i < 8; ++i) p.hull.push_back({(i & 1 ? 0.5f : -0.5f) * made->x, (i & 2 ? 0.5f : -0.5f) * made->y, (i & 4 ? 0.5f : -0.5f) * made->z});
        }
        Vec3 lo{}, hi{};
        const Vec3 s = p.transform.scale;
        if (p.mesh.find(k_bend_marker) != std::string::npos || std::abs(s.x) < 1e-5f || std::abs(s.y) < 1e-5f || std::abs(s.z) < 1e-5f) return known = false, std::nullopt;
        if (const std::optional<Vec3> size = MeshLibrary::box_size(p.mesh)) {
            lo = *size * -0.5f;
            hi = *size * 0.5f;
        } else if (!box_of(p.mesh, lo, hi)) {
            return known = false, std::nullopt;
        }
        known = true;
        const float sizes[3] = {(hi.x - lo.x) * std::abs(s.x), (hi.y - lo.y) * std::abs(s.y), (hi.z - lo.z) * std::abs(s.z)};
        const float from[3] = {lo.x, lo.y, lo.z}, to[3] = {hi.x, hi.y, hi.z};
        const Vec3 way = rotate(conjugate(p.transform.rotation), up);
        for (const float one : {way.x / s.x, way.y / s.y, way.z / s.z, from[0], from[1], from[2], to[0], to[1], to[2]}) {
            if (!(std::abs(one) < 9000.0f)) return known = false, std::nullopt; // (more than a name can say)
        }
        // (Over its two longer ways; across the third it is moved as its middle.)
        const u8 thin = sizes[0] <= sizes[1] && sizes[0] <= sizes[2] ? u8{0} : sizes[1] <= sizes[2] ? u8{1} : u8{2};
        Bend b;
        b.first = thin == 0 ? u8{1} : u8{0};
        b.second = thin == 2 ? u8{1} : u8{2};
        const u8 axes[2] = {b.first, b.second};
        for (usize i = 0; i < 2; ++i) {
            b.from[i] = static_cast<i32>(std::floor(static_cast<double>(from[axes[i]]) * 1e5));
            b.to[i] = std::max(b.from[i] + 1, static_cast<i32>(std::ceil(static_cast<double>(to[axes[i]]) * 1e5)));
            b.cells[i] = static_cast<i32>(std::clamp(std::ceil(static_cast<double>(sizes[axes[i]]) / k_cell - 0.05), 1.0, static_cast<double>(k_most_bend_cells)));
        }
        // (A gable's points go evenly from the walls' top to the roof, whichever way up it is drawn: few cells up it, more along.)
        if (wall && gable_like) {
            for (usize i = 0; i < 2; ++i) {
                const Vec3 a{axes[i] == 0 ? 1.0f : 0.0f, axes[i] == 1 ? 1.0f : 0.0f, axes[i] == 2 ? 1.0f : 0.0f};
                if (std::abs(dot(rotate(p.transform.rotation, a), up)) > 0.9f) b.cells[i] = std::min(b.cells[i], 2);
            }
        }
        const auto coarser = [&b](i32 most) { // (the way it is finest first)
            while ((b.cells[0] + 1) * (b.cells[1] + 1) > most && (b.cells[0] > 1 || b.cells[1] > 1)) --b.cells[b.cells[0] >= b.cells[1] ? 0 : 1];
        };
        coarser(121);
        b.way[0] = static_cast<i32>(std::lround(static_cast<double>(way.x / s.x) * 1e5));
        b.way[1] = static_cast<i32>(std::lround(static_cast<double>(way.y / s.y) * 1e5));
        b.way[2] = static_cast<i32>(std::lround(static_cast<double>(way.z / s.z) * 1e5));
        i32 most = 0;
        std::string path;
        for (;;) {
            most = 0;
            b.heights.clear();
            for (i32 k = 0; k <= b.cells[1]; ++k) {
                for (i32 i = 0; i <= b.cells[0]; ++i) {
                    float point[3] = {(lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, (lo.z + hi.z) * 0.5f};
                    point[b.first] = from[b.first] + (to[b.first] - from[b.first]) * static_cast<float>(i) / static_cast<float>(b.cells[0]);
                    point[b.second] = from[b.second] + (to[b.second] - from[b.second]) * static_cast<float>(k) / static_cast<float>(b.cells[1]);
                    const i32 mm = static_cast<i32>(std::lround(move(in_world(of_piece(p, {point[0], point[1], point[2]}))) * 1000.0));
                    b.heights.push_back(mm);
                    most = std::max(most, std::abs(mm));
                }
            }
            if (most == 0) return std::nullopt;
            if (!bend_ok(b)) return known = false, std::nullopt;
            path = p.mesh + bend_suffix(b);
            if (path.size() <= world::k_max_mesh_path_bytes) break;
            // (Its file has a long name: fewer heights, rather than a piece that is not bent at all.)
            if (b.heights.size() <= 4) return known = false, std::nullopt;
            coarser(static_cast<i32>(b.heights.size()) * 3 / 4);
        }
        p.mesh = std::move(path);
        const Vec3 by{static_cast<float>(b.way[0]) * 1e-5f, static_cast<float>(b.way[1]) * 1e-5f, static_cast<float>(b.way[2]) * 1e-5f};
        for (Vec3& h : p.hull) h = h + by * bend_at(b, h);
        any = true;
        return p;
    };
    world::Kit out = kit;
    const bool has_whole = world::has_whole(kit);
    if (has_whole) {
        for (world::KitPiece& p : out.pieces) {
            bool known = false;
            std::optional<world::KitPiece> b = p.whole ? bent(p, known) : std::nullopt;
            p = b ? std::move(*b) : p.whole && known ? p : moved(p);
        }
    } else {
        // Blocks that fill a box (a grey slab or wall) are drawn as that box while it is whole: bent as one.
        DVec3 lo{}, hi{};
        double filled = 0.0;
        bool blocks = kit.pieces.size() > 1;
        for (usize i = 0; i < kit.pieces.size() && blocks; ++i) {
            const world::KitPiece& p = kit.pieces[i];
            blocks = p.shape == world::Shape::cube && p.transform.rotation == Quat{} && p.parent == world::k_no_parent && p.material == kit.pieces[0].material;
            const Vec3 s = p.transform.scale;
            const DVec3 half{static_cast<double>(s.x) * 0.5, static_cast<double>(s.y) * 0.5, static_cast<double>(s.z) * 0.5};
            const DVec3 a = p.transform.position - half, c = p.transform.position + half;
            lo = i == 0 ? a : DVec3{std::min(lo.x, a.x), std::min(lo.y, a.y), std::min(lo.z, a.z)};
            hi = i == 0 ? c : DVec3{std::max(hi.x, c.x), std::max(hi.y, c.y), std::max(hi.z, c.z)};
            filled += 8.0 * half.x * half.y * half.z;
        }
        const DVec3 size = hi - lo;
        const double room = size.x * size.y * size.z;
        bool known = false;
        std::optional<world::KitPiece> whole;
        if (blocks && kit.pieces.size() < world::k_max_kit_pieces && room > 1e-9 && std::abs(filled - room) < room * 1e-3) {
            world::KitPiece all = kit.pieces[0];
            all.name = "whole";
            all.transform.position = (lo + hi) * 0.5;
            all.transform.scale = {static_cast<float>(size.x), static_cast<float>(size.y), static_cast<float>(size.z)};
            whole = bent(all, known);
            if (known && !whole) return std::nullopt; // (nothing of it moves)
        }
        if (whole) {
            whole->whole = true;
            whole->hull.clear();
            for (world::KitPiece& p : out.pieces) p = moved(p);
            out.pieces.insert(out.pieces.begin(), std::move(*whole));
        } else {
            for (world::KitPiece& p : out.pieces) {
                std::optional<world::KitPiece> b = bent(p, known);
                p = b ? std::move(*b) : known ? p : moved(p);
            }
        }
    }
    if (!any) return std::nullopt;
    // (The other ways it breaks: what they share with its own pieces is theirs as well.)
    if (!kit.other_cuts.empty()) {
        std::vector<world::Kit> ways(kit.other_cuts.begin(), kit.other_cuts.end());
        for (world::Kit& way : ways) {
            for (usize i = 0; i < way.pieces.size(); ++i) {
                if (i < kit.pieces.size() && way.pieces[i] == kit.pieces[i]) way.pieces[i] = out.pieces[i];
                else way.pieces[i] = moved(way.pieces[i]);
            }
        }
        out.other_cuts.set(std::move(ways));
    }
    std::string of;
    for (const world::KitPiece& p : out.pieces) {
        char place[160];
        const world::Transform& t = p.transform;
        std::snprintf(place, sizeof place, "|%.4f %.4f %.4f %.4f %.4f %.4f %.4f", t.position.x, t.position.y, t.position.z, static_cast<double>(t.rotation.x),
                      static_cast<double>(t.rotation.y), static_cast<double>(t.rotation.z), static_cast<double>(t.rotation.w));
        of += p.mesh;
        of += place;
    }
    out.name = numbered_by(kit.name, " bent ", kit.name + of);
    if (!out.other_cuts.empty()) world::match_cuts(out);
    return out;
}

std::vector<i16> brushed(const RoofFrame& frame, std::span<const i16> shape, RoofBrush brush, double along, double across, double radius, double by) {
    std::vector<i16> out(shape.begin(), shape.end());
    if (out.size() != k_along * k_across) out.assign(k_along * k_across, 0);
    if (!frame.there() || radius <= 0.0) return out;
    const std::vector<i16> was = out;
    const double wide = frame.length + 2.0 * frame.ends, deep = frame.span + 2.0 * frame.eaves;
    const auto value = [&](i64 a, i64 c) {
        a = std::clamp<i64>(a, 0, static_cast<i64>(k_along) - 1);
        c = std::clamp<i64>(c, 0, static_cast<i64>(k_across) - 1);
        return static_cast<double>(was[static_cast<usize>(c) * k_along + static_cast<usize>(a)]);
    };
    // (Never narrower than the map can hold.)
    radius = std::max(radius, 1.5 * std::max(wide / static_cast<double>(k_along - 1), deep / static_cast<double>(k_across - 1)));
    for (usize c = 0; c < k_across; ++c) {
        for (usize a = 0; a < k_along; ++a) {
            const double dx = (static_cast<double>(a) / static_cast<double>(k_along - 1) - along) * wide;
            const double dz = (static_cast<double>(c) / static_cast<double>(k_across - 1) - across) * deep;
            const double near = 1.0 - std::sqrt(dx * dx + dz * dz) / radius;
            if (near <= 0.0) continue;
            const double w = smooth(near);
            const auto ia = static_cast<i64>(a), ic = static_cast<i64>(c);
            double to = value(ia, ic);
            if (brush == RoofBrush::raise) {
                to += w * by * 1000.0;
            } else {
                const double mean = (value(ia - 1, ic) + value(ia + 1, ic) + value(ia, ic - 1) + value(ia, ic + 1)) * 0.25;
                to += (mean - to) * std::clamp(w * std::abs(by), 0.0, 1.0);
            }
            out[c * k_along + a] = static_cast<i16>(std::lround(std::clamp(to, -static_cast<double>(world::k_most_roof_shape), static_cast<double>(world::k_most_roof_shape))));
        }
    }
    if (std::all_of(out.begin(), out.end(), [](i16 v) { return v == 0; })) out.clear();
    return out;
}

} // namespace giant::editor
