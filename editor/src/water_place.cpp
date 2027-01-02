#include "water_place.h"

#include "editor_commands.h"
#include "physics_state.h"
#include "water_wake.h"
#include "world_streaming.h"

#include "giant/core/assert.h"
#include "giant/world/water.h"
#include "giant/world/water_bed.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

namespace giant::editor {

namespace {

using ai::CommandContext;
using ai::CommandResult;
using ai::Json;
using world::CellCoord;
using world::RiverPoint;
using world::Terrain;
using world::Water;
using world::WaterKind;
using world::WaterPoint;
using Waters = std::vector<Water>;

// (Light lost a metre by colour: clear water takes the red first; what lives and floats in it takes the blue.)
constexpr std::array<WaterPreset, 10> k_presets{{
    {"mountain_lake", "Mountain lake", "Clear and deep blue-green, nearly still.", WaterKind::lake,
     {0.012f, 0.055f, 0.065f}, {0.40f, 0.075f, 0.055f}, 0.04f, 0.6f, 1.0f, 60.0f, 8.0f, 4.0f},
    {"calm_pond", "Calm pond", "Small, green and a little cloudy, hardly a ripple.", WaterKind::lake,
     {0.045f, 0.065f, 0.022f}, {0.60f, 0.26f, 0.48f}, 0.3f, 0.25f, 1.0f, 18.0f, 4.0f, 1.2f, 0.0f, 0.6f},
    {"swamp", "Swamp", "Brown and murky, still as glass.", WaterKind::lake,
     {0.050f, 0.040f, 0.016f}, {1.10f, 1.40f, 2.60f}, 0.55f, 0.1f, 0.5f, 40.0f, 6.0f, 0.8f, 0.0f, 0.9f},
    {"glacier_lake", "Glacier lake", "Milky turquoise from rock flour.", WaterKind::lake,
     {0.10f, 0.23f, 0.24f}, {0.50f, 0.12f, 0.10f}, 0.45f, 0.6f, 1.0f, 60.0f, 8.0f, 4.0f},
    {"mountain_brook", "Mountain brook", "Narrow, clear and fast.", WaterKind::river,
     {0.020f, 0.050f, 0.050f}, {0.42f, 0.09f, 0.07f}, 0.05f, 1.0f, 3.0f, 80.0f, 5.0f, 0.7f, 0.05f},
    {"wide_river", "Wide river", "Broad, green and steady.", WaterKind::river,
     {0.035f, 0.065f, 0.040f}, {0.55f, 0.22f, 0.32f}, 0.25f, 1.0f, 1.4f, 200.0f, 24.0f, 3.0f, 0.012f},
    {"muddy_river", "Muddy river", "Brown with silt after rain.", WaterKind::river,
     {0.19f, 0.13f, 0.065f}, {0.60f, 0.90f, 1.60f}, 0.85f, 1.0f, 2.0f, 160.0f, 16.0f, 2.5f, 0.015f},
    // (The seas' own colours, strong enough to tell them apart over the same shallow ground: seen from a shore
    // the three first presets were one teal, PC water_place1. The open sea takes the green too within a few
    // metres; the tropical one is clear with bright turquoise in it; the northern one is cloudy grey-green.)
    {"open_ocean", "Open ocean", "Deep blue with a full swell.", WaterKind::sea,
     {0.004f, 0.022f, 0.085f}, {0.55f, 0.16f, 0.035f}, 0.12f, 1.4f, 1.0f, 0.0f, 8.0f, 0.0f, 0.0f, 0.0f, 1.2f},
    {"tropical_sea", "Tropical sea", "Turquoise shallows over sand, light waves.", WaterKind::sea,
     {0.020f, 0.21f, 0.20f}, {0.30f, 0.035f, 0.045f}, 0.16f, 0.6f, 1.0f, 0.0f, 8.0f, 0.0f, 0.0f, 0.0f, 0.4f},
    {"northern_sea", "Northern sea", "Cold, dark green-grey and rough.", WaterKind::sea,
     {0.040f, 0.060f, 0.052f}, {0.70f, 0.38f, 0.42f}, 0.6f, 2.2f, 1.0f, 0.0f, 8.0f, 0.0f, 0.0f, 0.0f, 3.0f},
}};

Json triple(const Vec3& v) { return Json::array({v.x, v.y, v.z}); }

Json number(double minimum, double maximum, const char* description) {
    return {{"type", "number"}, {"minimum", minimum}, {"maximum", maximum}, {"description", description}};
}

Water* find(Waters& waters, const std::string& name) {
    const auto it = std::find_if(waters.begin(), waters.end(), [&](const Water& w) { return w.name == name; });
    return it == waters.end() ? nullptr : &*it;
}

// To the bit (a hole's height is no number, and equal to none).
bool same(const Terrain::Heights& a, const Terrain::Heights& b) {
    return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * sizeof(a[0])) == 0;
}

std::pair<i32, i32> key(CellCoord c) { return {c.z, c.x}; }
CellCoord cell_of(std::pair<i32, i32> k) { return {k.second, k.first}; }

bool has_bed(const Water& w) { return w.bed_depth > 0.0f && w.kind != WaterKind::sea && !w.from_recipe; }

world::WaterBed bed_of(const Water& w) {
    world::WaterBed bed;
    bed.depth = w.bed_depth;
    return bed;
}

// Where it lies and how deep: what its bed goes by.
bool same_bed(const Water& a, const Water& b) {
    return a.kind == b.kind && a.bed_depth == b.bed_depth && a.outline == b.outline && a.path == b.path &&
           (a.kind == WaterKind::river || a.level == b.level);
}

Json answer(const Water& w, const WaterShaping& shaping) {
    Json j = {{"name", w.name},
              {"kind", std::string(world::water_kind_name(w.kind))},
              {"bed_depth", w.bed_depth},
              {"tiles_changed", shaping.tiles_changed()}};
    if (w.kind == WaterKind::river) {
        Json path = Json::array();
        for (const RiverPoint& p : w.path) path.push_back({{"x", p.x}, {"z", p.z}, {"width", p.width}, {"level", p.level}});
        j["path"] = std::move(path);
    } else {
        j["level"] = w.level;
        if (w.kind == WaterKind::lake) {
            Json outline = Json::array();
            for (const WaterPoint& p : w.outline) outline.push_back(Json::array({p.x, p.z}));
            j["outline"] = std::move(outline);
        }
    }
    return j;
}

// The way a river runs on from (x, z), looked at `reach` metres round it: down the ground's steepest fall, or,
// where that is more than `most_fall` a metre (over 0), the way that falls most without falling more (a broad
// river winds round a hill, it does not run straight down it; on a steep one that is along its side); with none
// (every way falls faster, or rises), the one that falls least: its bed is cut into the rise it comes down
// (ease_fall), where water run up a rise would lie under the ground. With `on` (the way it came: not both 0), only
// ways that go on with it, never back, and of the ways that fall within `most_fall` the one that turns least: a
// river that took the most fall it may at every stretch ran in zigzags of sharp corners, a canal's (PC
// water_place4), where one that goes on as it came winds. Level ground: along x, or on as it came.
// And none that turn back on `first` (the way its first stretch ran: not both 0): it ends up hooked round on itself else.
void downhill(const Terrain& t, double x, double z, double reach, double most_fall, double on_x, double on_z, double first_x, double first_z,
              double& way_x, double& way_z) {
    const bool on = on_x != 0.0 || on_z != 0.0;
    way_x = on ? on_x : 1.0;
    way_z = on ? on_z : 0.0;
    const auto here = t.height_at(x, z);
    if (!here || !std::isfinite(*here)) return;
    const double most = most_fall > 0.0 ? -most_fall * reach * 1.5 : 0.0; // (the sum of a fall of most_fall at both looks)
    double least = 0.0;                                                 // the steepest fall's (the two looks' sum: under 0)
    double steep_x = way_x, steep_z = way_z;
    double gentle = 0.0, gentle_x = 0.0, gentle_z = 0.0; // the most fall within most_fall
    double fast = 0.0, fast_x = 0.0, fast_z = 0.0;       // the least fall over it
    bool some_gentle = false, some_fast = false;
    double straight = -2.0; // with `on`: how far the gentle way found goes on as it came
    // (A river that keeps to a fall is looked for four times as finely: on a hillside the ways that fall little
    // lie within a few degrees of level.)
    const int ways = most < 0.0 ? 64 : 16;
    for (int k = 0; k < ways; ++k) {
        const double a = k * (6.283185307179586 / ways);
        const double dx = std::cos(a), dz = std::sin(a);
        const double onward = on ? dx * on_x + dz * on_z : 1.0;
        if (on && onward < 0.5) continue;
        if (dx * first_x + dz * first_z < 0.0) continue;
        double sum = 0.0;
        bool whole = true;
        for (const double share : {0.5, 1.0}) {
            const auto h = t.height_at(x + dx * reach * share, z + dz * reach * share);
            whole = whole && h && std::isfinite(*h);
            if (whole) sum += *h - *here;
        }
        if (!whole) continue;
        if (sum < least - 1e-6) {
            least = sum;
            steep_x = dx;
            steep_z = dz;
        }
        if (most < 0.0 && sum < -1e-6) {
            if (sum >= most && (!some_gentle || (on ? onward > straight : sum < gentle))) {
                some_gentle = true;
                straight = onward;
                gentle = sum;
                gentle_x = dx;
                gentle_z = dz;
            } else if (sum < most && (!some_fast || sum > fast)) {
                some_fast = true;
                fast = sum;
                fast_x = dx;
                fast_z = dz;
            }
        }
    }
    way_x = steep_x;
    way_z = steep_z;
    if (most < 0.0 && least < most) {
        way_x = some_gentle ? gentle_x : fast_x;
        way_z = some_gentle ? gentle_z : fast_z;
    }
}

// A new river `length` metres long from (x, z): each stretch down the ground from the last (falling `most_fall` a
// metre at most, where the ground lets it: downhill), bending a little.
std::vector<RiverPoint> new_path(const Terrain& t, double x, double z, double length, float width, float level, double most_fall) {
    // (A river that keeps to a fall has twice the stretches: its bends are found, and round with more of them.)
    const int k_points = most_fall > 0.0 ? 9 : 5;
    const double step = length / (k_points - 1);
    std::vector<RiverPoint> path;
    double way_x = 0.0, way_z = 0.0;
    double first_x = 0.0, first_z = 0.0;
    for (int k = 0; k < k_points; ++k) {
        path.push_back({x, z, width, level});
        double to_x, to_z;
        const bool keeps = most_fall > 0.0 && k > 0; // (a river of no kind: the ground's way, as ever)
        downhill(t, x, z, step, most_fall, keeps ? way_x : 0.0, keeps ? way_z : 0.0, keeps ? first_x : 0.0, keeps ? first_z : 0.0, to_x, to_z);
        if (k == 0) first_x = to_x, first_z = to_z;
        if (k > 0 && !keeps) {
            // (Never back on itself: the ground's way counts half the river's own. One that keeps to a fall goes
            // the way found, which is never back: turned from it, it would run up the next rise or down the hill.)
            const double bend = k % 2 == 0 ? 0.25 : -0.25;
            to_x = way_x + 0.5 * to_x - bend * way_z;
            to_z = way_z + 0.5 * to_z + bend * way_x;
            const double l = std::hypot(to_x, to_z);
            to_x /= l;
            to_z /= l;
        }
        way_x = to_x;
        way_z = to_z;
        x += way_x * step;
        z += way_z * step;
    }
    return path;
}

// A river's levels (lay_river's, by the ground) eased so that it falls `most_fall` a metre at most: from its
// end up, each point no higher over the next than that (its bed cut deeper into the rise it comes down, never
// its water raised over the ground), but cut no more than k_ease_cut under where the ground put it (a river in a trench deeper than its
// banks is no river: there it falls as the ground does, and runs white where that is fast). 0: as they are.
constexpr float k_ease_cut = 4.0f;
float eased(const RiverPoint& from, const RiverPoint& to, double most_fall) {
    const double run = std::hypot(to.x - from.x, to.z - from.z);
    const auto most = static_cast<float>(static_cast<double>(to.level) + most_fall * run);
    return std::isfinite(most) ? std::min(from.level, std::max(most, from.level - k_ease_cut)) : from.level;
}
void ease_fall(std::vector<RiverPoint>& path, double most_fall) {
    if (!(most_fall > 0.0)) return;
    for (usize i = path.size(); i-- > 1;) path[i - 1].level = eased(path[i - 1], path[i], most_fall);
}

// A river's path with its bends rounded: each corner cut (Chaikin's way: the stretch before it gives the point
// three quarters along it, the one after the point a quarter along, the corner itself goes), so a bend becomes
// two of half the turn; widths and levels as they are along the stretches, so it runs no more uphill than it did.
// A river drawn through few points bends in corners between straight stretches, with its bed cut square beside
// them (PC water_place5). Its ends stay. So does a corner at the lip or the foot of a stretch steep enough for a
// waterfall (WaterMeshes::k_plunge_slope; cut, the fall would be spread over three gentler stretches: a rapid, or
// nothing), and one with a stretch beside it shorter than k_round_share of its width (k_round_least at least:
// finer shows nothing, and every point is ground dug again), so rounding ends. (At three quarters of it a broad
// river's bend was cut once: still two corners, PC water_place6.) The path as it is where that would be too many
// points, or no corner is left to cut.
constexpr double k_fall_slope = 0.35; // WaterMeshes::k_plunge_slope
constexpr double k_round_share = 0.3;
constexpr double k_round_least = 2.5; // metres
std::vector<RiverPoint> rounded(const std::vector<RiverPoint>& path) {
    const usize n = path.size();
    if (n < 3 || 2 * n - 2 > world::k_max_water_points) return path;
    const auto run = [&path](usize q) { return std::hypot(path[q + 1].x - path[q].x, path[q + 1].z - path[q].z); };
    const auto steep = [&path, &run](usize q) {
        const double drop = static_cast<double>(path[q].level) - static_cast<double>(path[q + 1].level);
        return drop > 0.0 && drop >= k_fall_slope * run(q);
    };
    // Corner j (a point with a stretch either side) stays as it is.
    const auto stays = [&](usize j) {
        if (j == 0 || j + 1 >= n) return true;
        const double least = std::max(k_round_least, k_round_share * static_cast<double>(path[j].width));
        return steep(j - 1) || steep(j) || run(j - 1) < least || run(j) < least;
    };
    const auto along = [](const RiverPoint& a, const RiverPoint& b, double t) {
        RiverPoint p = a;
        p.x = a.x + (b.x - a.x) * t;
        p.z = a.z + (b.z - a.z) * t;
        p.width = static_cast<float>(static_cast<double>(a.width) + (static_cast<double>(b.width) - static_cast<double>(a.width)) * t);
        p.level = static_cast<float>(static_cast<double>(a.level) + (static_cast<double>(b.level) - static_cast<double>(a.level)) * t);
        // (Never over the point above it: a float's rounding.)
        p.level = std::clamp(p.level, std::min(a.level, b.level), std::max(a.level, b.level));
        return p;
    };
    // (A few corners left among many, each a hair over: done, not a point more a press for ever.)
    usize cut = 0;
    for (usize j = 1; j + 1 < n; ++j) cut += stays(j) ? usize{0} : usize{1};
    if (4 * cut < n - 2) return path;
    std::vector<RiverPoint> out;
    out.reserve(2 * n);
    out.push_back(path.front());
    // (A path that doubles back gives the same place twice: once.)
    const auto add = [&out](const RiverPoint& p) {
        if (p.x != out.back().x || p.z != out.back().z) out.push_back(p);
    };
    for (usize i = 0; i + 1 < n; ++i) {
        if (!stays(i)) add(along(path[i], path[i + 1], 0.25));
        add(stays(i + 1) ? path[i + 1] : along(path[i], path[i + 1], 0.75));
    }
    return out;
}

// A lake's shore with its corners rounded, the same way: a pond drawn with a few clicks had straight sides that met
// in corners (PC water_place9). A corner is cut while that moves the shore by k_round_shows or more, whatever the
// length of its sides (of a pond's many short ones a point dragged out left a spike), and where nothing of the shore
// reaches into what is cut off (a shore that did not cross itself does not after). Points given twice count once.
constexpr double k_round_shows = 0.1; // metres
class ShoreCorners {
public:
    explicit ShoreCorners(const std::vector<WaterPoint>& shore) {
        for (const WaterPoint& p : shore) {
            if (m_points.empty() || !(p == m_points.back())) m_points.push_back(p);
        }
        while (m_points.size() > 1 && m_points.back() == m_points.front()) m_points.pop_back();
    }
    usize count() const { return m_points.size() < 3 || 2 * m_points.size() > world::k_max_water_points ? 0 : m_points.size(); }
    const WaterPoint& at(usize j) const { return m_points[j]; }
    // The cut's two ends: a quarter along each side from the corner.
    WaterPoint before(usize j) const { return toward(j, (j + m_points.size() - 1) % m_points.size()); }
    WaterPoint after(usize j) const { return toward(j, (j + 1) % m_points.size()); }
    bool cut(usize j) const {
        const WaterPoint a = before(j), b = after(j), c = m_points[j];
        const double across = std::hypot(b.x - a.x, b.z - a.z), twice = side(a, b, c);
        if (!(across > 0.0) || !(std::abs(twice) >= k_round_shows * across)) return false;
        for (usize k = 0; k < m_points.size(); ++k) {
            if (k == j) continue;
            const WaterPoint& p = m_points[k];
            const double u = side(a, b, p), v = side(b, c, p), w = side(c, a, p);
            if (twice > 0.0 ? u >= 0.0 && v >= 0.0 && w >= 0.0 : u <= 0.0 && v <= 0.0 && w <= 0.0) return false;
        }
        return true;
    }

private:
    static double side(const WaterPoint& a, const WaterPoint& b, const WaterPoint& p) { return (b.x - a.x) * (p.z - a.z) - (b.z - a.z) * (p.x - a.x); }
    WaterPoint toward(usize a, usize b) const {
        return {m_points[a].x + 0.25 * (m_points[b].x - m_points[a].x), m_points[a].z + 0.25 * (m_points[b].z - m_points[a].z)};
    }
    std::vector<WaterPoint> m_points;
};

// A new river's widths, about the one it has from end to end: broader and narrower along its course (no two the
// same: by where it begins), and growing from a narrow source. As wide all the way, its banks two parallel lines
// and its end square across, it was a canal however it wound (PC water_place6). Never by more a metre than its
// banks can follow (WaterMeshes::steps_in_width).
// `least`: no narrower than this (its bed is dug that wide: world::dig_water_bed).
void vary_widths(std::vector<RiverPoint>& path, double least) {
    double length = 0.0;
    for (usize i = 0; i + 1 < path.size(); ++i) length += std::hypot(path[i + 1].x - path[i].x, path[i + 1].z - path[i].z);
    if (!(length > 1e-6) || !(path.front().width > 0.0f)) return;
    constexpr double k_turn = 6.283185307179586;
    const double width = path.front().width;
    const double phase = std::fmod(std::abs(path.front().x * 0.37 + path.front().z * 0.73), k_turn);
    const double grows = 3.0 * width; // metres from its source to its whole width
    const double share = std::min(1.0, 0.4 * length / grows); // (a short one varies less: as steeply, not more)
    const double low = std::min(std::max(0.5, least), width);
    // (No wave shorter than its points can show: a long narrow river's widths jumped from point to point.)
    const double apart = 4.0 * length / static_cast<double>(path.size() - 1);
    double s = 0.0;
    for (usize i = 0; i < path.size(); ++i) {
        if (i > 0) s += std::hypot(path[i].x - path[i - 1].x, path[i].z - path[i - 1].z);
        const double t = std::clamp(s / std::min(grows, 0.4 * length), 0.0, 1.0), grown = t * t * (3.0 - 2.0 * t);
        const double wave = 0.14 * std::sin(k_turn * s / std::max(7.0 * width, apart) + phase) + 0.07 * std::sin(k_turn * s / std::max(3.3 * width, apart) + 2.0 * phase);
        path[i].width = static_cast<float>(std::clamp(width * (1.0 + share * (wave * grown - 0.6 * (1.0 - grown))), low, 2000.0));
    }
}

// The fall a river keeps to while it has a ready-made river's look (its own colours: the ground's, 0).
double kept_fall(const Water& w) {
    const WaterPreset* p = w.kind == WaterKind::river ? water_preset_of(w) : nullptr;
    return p != nullptr && p->kind == WaterKind::river ? static_cast<double>(p->fall) : 0.0;
}

// A new lake about `size` metres across round (x, z): round, with a few easy bays (no two the same: by where it is).
std::vector<WaterPoint> new_shore(double x, double z, double size) {
    // (So many that a side strays k_stray or so from the curve, twice that in its bays, up to 256: of 12, a
    // pond's were straight lines to the eye.)
    constexpr double k_stray = 0.1; // metres
    const double half = std::max(0.5 * size, 0.5);
    const int points = std::clamp(static_cast<int>(std::ceil(3.141592653589793 / std::acos(std::max(1.0 - k_stray / half, 0.0)))), 12, 256);
    const double turn = std::fmod(std::abs(x * 0.37 + z * 0.73), 6.283185307179586);
    std::vector<WaterPoint> shore;
    for (int k = 0; k < points; ++k) {
        const double a = k * 6.283185307179586 / points;
        const double r = 0.5 * size * (1.0 + 0.14 * std::sin(2.0 * a + turn) + 0.08 * std::sin(3.0 * a + 2.0 * turn));
        shore.push_back({x + r * std::cos(a), z + r * std::sin(a)});
    }
    return shore;
}

double ground_at(const Terrain& t, double x, double z) {
    const auto h = t.height_at(x, z);
    return h && std::isfinite(*h) ? *h : 0.0;
}

void add(ai::CommandRegistry& registry, EditorState& state, ai::CommandDesc desc) {
    desc.run = [&state, run = std::move(desc.run)](const Json& args, CommandContext& context) {
        const PhysicsState::GroundAsSaved as_authored(state.physics, state.scene);
        return run(args, context);
    };
    const bool added = registry.add(std::move(desc));
    GIANT_ASSERT(added, "water command could not be registered");
}

} // namespace

std::vector<world::RiverPoint> rounded_river(const std::vector<world::RiverPoint>& path) { return rounded(path); }
bool shore_rounds(const std::vector<world::WaterPoint>& shore) {
    const ShoreCorners corners(shore);
    for (usize j = 0; j < corners.count(); ++j) {
        if (corners.cut(j)) return true;
    }
    return false;
}
std::vector<world::WaterPoint> rounded_shore(const std::vector<world::WaterPoint>& shore) {
    if (!shore_rounds(shore)) return shore;
    const ShoreCorners corners(shore);
    std::vector<WaterPoint> out;
    out.reserve(2 * corners.count());
    for (usize j = 0; j < corners.count(); ++j) {
        if (corners.cut(j)) {
            out.push_back(corners.before(j));
            out.push_back(corners.after(j));
        } else {
            out.push_back(corners.at(j));
        }
    }
    return out;
}

float river_width(const Water& w) {
    double sum = 0.0, length = 0.0;
    for (usize i = 0; i + 1 < w.path.size(); ++i) {
        const double run = std::hypot(w.path[i + 1].x - w.path[i].x, w.path[i + 1].z - w.path[i].z);
        sum += 0.5 * (static_cast<double>(w.path[i].width) + static_cast<double>(w.path[i + 1].width)) * run;
        length += run;
    }
    if (length > 1e-6) return static_cast<float>(sum / length);
    return w.path.empty() ? 0.0f : w.path.front().width;
}

float usual_bed_depth(const Water& w) {
    if (w.kind == WaterKind::river) {
        return std::clamp(0.12f * river_width(w), 0.5f, 4.0f);
    }
    double x0, z0, x1, z1;
    if (!world::water_bounds(w, x0, z0, x1, z1)) return 1.5f;
    return std::clamp(static_cast<float>(0.06 * std::min(x1 - x0, z1 - z0)), 0.6f, 5.0f);
}

WaterShaping::Under& WaterShaping::under() { return m_unders[m_state.scene_generation]; }

WaterShaping::Tiles WaterShaping::tiles_of(const Tiles& of) const {
    const Terrain& t = m_state.scene.terrain;
    Tiles out;
    for (const auto& [k, tile] : of) {
        if (const Terrain::Heights* h = t.find(cell_of(k))) out.emplace(k, Tile{*h, t.version(cell_of(k))});
    }
    return out;
}

void WaterShaping::put_back(const Tiles& tiles) {
    Terrain& t = m_state.scene.terrain;
    for (const auto& [k, tile] : tiles) {
        // (Ground of another spacing since: left. One gone with its part of an open world comes back, as a sculpt's
        // undo brings it. As it is already: its version too, so nothing is built again for it.)
        const Terrain::Heights* now = t.find(cell_of(k));
        const bool fits = tile.heights.size() == static_cast<usize>(t.samples()) * t.samples();
        if (fits && (now == nullptr || t.version(cell_of(k)) != tile.version || !same(*now, tile.heights))) {
            t.restore(cell_of(k), tile.heights, tile.version);
        }
    }
}

// The ground of a tile without the beds dug in it, when it is `now`.
Terrain::Heights WaterShaping::ground_under(std::pair<i32, i32> cell, const Terrain::Heights& now) const {
    Terrain::Heights out = now;
    const auto scene = m_unders.find(m_state.scene_generation);
    if (scene == m_unders.end()) return out;
    const auto it = scene->second.find(cell);
    if (it == scene->second.end() || it->second->left.size() != now.size()) return out;
    const Dug& dug = *it->second;
    const bool same_recipe = dug.recipe == m_recipe || *dug.recipe == *m_recipe;
    for (usize i = 0; i < out.size(); ++i) {
        if (now[i] == dug.left[i]) {
            out[i] = dug.ground[i];
        } else if (!same_recipe && dug.ground[i] != dug.left[i] && std::isfinite(now[i]) && std::isfinite(dug.left[i]) &&
                   std::isfinite(dug.ground[i])) {
            out[i] = std::clamp(dug.ground[i] + (now[i] - dug.left[i]), -world::k_max_terrain_height, world::k_max_terrain_height);
        }
    }
    return out;
}

void WaterShaping::keep(std::span<const CellCoord> cells) {
    const Terrain& t = m_state.scene.terrain;
    for (const CellCoord c : cells) {
        const Terrain::Heights* now = t.find(c);
        if (now == nullptr || m_base.contains(key(c))) continue;
        m_ground.emplace(key(c), ground_under(key(c), *now));
        m_base.emplace(key(c), Tile{*now, t.version(c)});
    }
}

void WaterShaping::remember(std::pair<i32, i32> cell, Terrain::Heights ground, const Terrain::Heights& left) {
    Under& all = under();
    if (same(left, ground)) {
        all.erase(cell);
        return;
    }
    std::shared_ptr<const Dug>& at = all[cell];
    // (As it was: the undo steps share it.)
    if (at != nullptr && same(at->left, left) && same(at->ground, ground) && (at->recipe == m_recipe || *at->recipe == *m_recipe)) return;
    at = std::make_shared<const Dug>(Dug{std::move(ground), left, m_recipe});
}

bool WaterShaping::can_dig(const Water& w) const { return world::water_bed_cells(m_state.scene.terrain, w, bed_of(w)).has_value(); }

// Why a body's bed cannot be dug, or filled, now.
std::optional<std::string> WaterShaping::cannot_dig(const Water& w) const {
    std::vector<CellCoord> missing;
    if (!world::water_bed_cells(m_state.scene.terrain, w, bed_of(w), &missing)) {
        return "\"" + w.name + "\" covers too much ground to dig a bed for: bed_depth 0 leaves the ground alone";
    }
    if (m_state.world != nullptr && m_state.world->active(m_state.scene_generation)) {
        for (const CellCoord c : missing) {
            if (m_state.world->ground_on_disk(c)) {
                return "\"" + w.name + "\" has its bed in ground that is saved in the open world and not loaded yet (cell [" +
                       std::to_string(c.x) + ", " + std::to_string(c.z) + "]): bring the camera near it, or bed_depth 0 leaves the ground alone";
            }
        }
    }
    return std::nullopt;
}

// The bodies with a bed in the ground worked on (m_base), and the one called `name`, in their order.
std::vector<const Water*> WaterShaping::beds_touched(const std::string& name) const {
    std::vector<const Water*> out;
    for (const Water& w : m_state.scene.water) {
        if (!has_bed(w)) continue;
        const auto cells = world::water_bed_cells(m_state.scene.terrain, w, bed_of(w));
        if (!cells) continue;
        if (w.name == name || std::any_of(cells->begin(), cells->end(), [&](CellCoord c) { return m_base.contains(key(c)); })) out.push_back(&w);
    }
    return out;
}

void WaterShaping::begin(CommandContext& context, const std::string& name) {
    while (m_unders.size() > 8 && m_unders.begin()->first != m_state.scene_generation) m_unders.erase(m_unders.begin());
    if (m_recipe == nullptr || !(*m_recipe == m_state.scene.recipe)) {
        m_recipe = std::make_shared<const world::GroundRecipe>(m_state.scene.recipe);
    }
    m_name = name;
    m_uncovered = false;
    m_base.clear();
    m_ground.clear();
    m_left.clear();
    m_tiles_changed = 0;
    m_waters_left = m_state.scene.water;
    m_under_left = under();
    m_joins = context.merging() && m_step != nullptr && !m_step->undone && m_step->group == context.merge_group() &&
              m_step->name == name;
    if (m_joins) {
        m_name = m_step->old_name;
        m_left = tiles_of(m_step->before);
        put_back(m_step->before);
        m_state.scene.water = m_step->waters_before;
        under() = m_step->under_before;
    }
}

void WaterShaping::uncover() {
    if (m_uncovered) return;
    m_uncovered = true;
    Terrain& t = m_state.scene.terrain;
    const Water* was = find(m_state.scene.water, m_name);
    if (was == nullptr || !has_bed(*was)) return;
    const auto cells = world::water_bed_cells(t, *was, bed_of(*was));
    if (!cells) return; // (finish refuses, unless it is taken away)
    keep(*cells);
    for (const CellCoord c : *cells) {
        const Terrain::Heights& ground = m_ground.at(key(c));
        if (!same(ground, *t.find(c))) t.restore(c, ground, t.version(c));
    }
}

// The scene as before begin.
std::string WaterShaping::give_up(std::string why) {
    put_back(m_base);
    put_back(m_left);
    m_state.scene.water = std::move(m_waters_left);
    under() = std::move(m_under_left);
    return why;
}

// `was` keeps no bed any more: the ground stays as it is, and what its bed made of it is the ground from now on. (What
// other beds made there is still theirs: found by digging those alone.)
void WaterShaping::let_go(const Water& was) {
    Terrain& t = m_state.scene.terrain;
    const auto cells = world::water_bed_cells(t, was, bed_of(was));
    if (!cells) return;
    keep(*cells);
    const std::vector<const Water*> others = beds_touched({});
    for (const Water* w : others) keep(*world::water_bed_cells(t, *w, bed_of(*w)));
    for (const auto& [k, ground] : m_ground) t.restore(cell_of(k), ground, t.version(cell_of(k)));
    std::vector<CellCoord> changed;
    for (const Water* w : others) world::dig_water_bed(t, *w, bed_of(*w), m_state.scene.water, changed);
    for (const auto& [k, base] : m_base) {
        const Terrain::Heights& theirs = *t.find(cell_of(k));
        Terrain::Heights ground = m_ground.at(k);
        for (usize i = 0; i < ground.size(); ++i) {
            if (theirs[i] != base.heights[i]) ground[i] = base.heights[i];
        }
        remember(k, std::move(ground), base.heights);
        t.restore(cell_of(k), base.heights, base.version);
    }
}

std::optional<std::string> WaterShaping::finish(CommandContext& context, std::optional<Water> now) {
    Terrain& t = m_state.scene.terrain;
    Waters& waters = m_state.scene.water;
    const Waters waters_base = waters;
    const Water* at_first = find(waters, m_name);
    const std::optional<Water> was = at_first != nullptr ? std::optional<Water>(*at_first) : std::nullopt;
    const bool had_bed = was && has_bed(*was);
    // (Made a sea, or a recipe's, it leaves its bed as one taken away does.)
    const bool lets_go = !m_uncovered && had_bed && now && now->bed_depth == 0.0f && now->kind != WaterKind::sea;
    const bool moved = m_uncovered || !was || !now || !same_bed(*was, *now);
    if (moved && !lets_go) {
        if (had_bed) {
            // (One that can no longer be told where it was dug may still be taken away: its bed stays.)
            const bool known = world::water_bed_cells(t, *was, bed_of(*was)).has_value();
            if (known || now) {
                if (auto why = cannot_dig(*was)) return give_up(std::move(*why));
            }
        }
        if (now && has_bed(*now)) {
            if (auto why = cannot_dig(*now)) return give_up(std::move(*why));
        }
        uncover();
    }
    const std::string name = now ? now->name : m_name;
    if (Water* at = find(waters, m_name)) {
        if (now) {
            *at = std::move(*now);
        } else {
            waters.erase(waters.begin() + (at - waters.data()));
        }
    } else if (now) {
        waters.push_back(std::move(*now));
    }
    if (lets_go) {
        let_go(*was);
    } else if (moved) {
        // Dug again: this one, and every bed that lay in the ground put back.
        const std::vector<const Water*> dig = beds_touched(name);
        for (const Water* w : dig) keep(*world::water_bed_cells(t, *w, bed_of(*w)));
        std::vector<CellCoord> changed;
        for (const Water* w : dig) world::dig_water_bed(t, *w, bed_of(*w), waters, changed);
        for (const auto& [k, base] : m_base) {
            const Terrain::Heights& left = *t.find(cell_of(k));
            remember(k, std::move(m_ground.at(k)), left);
            if (same(left, base.heights)) {
                if (t.version(cell_of(k)) != base.version) t.restore(cell_of(k), base.heights, base.version);
            } else {
                ++m_tiles_changed;
            }
        }
    }
    // Its bed moved or gone, the pools the live water left in it (settle_water: "<name> pool 3") stand on ground that
    // is no longer there: they go with it, and what the water does in the new bed leaves its own.
    const bool bed_left = moved && !lets_go && had_bed;
    if (bed_left) {
        double x0 = 0.0, z0 = 0.0, x1 = 0.0, z1 = 0.0;
        if (world::water_bounds(*was, x0, z0, x1, z1)) {
            const std::string start = m_name + " pool ";
            std::erase_if(waters, [&](const Water& w) {
                if (w.kind != WaterKind::lake || w.from_recipe || has_bed(w) || !w.name.starts_with(start)) return false;
                if (w.name.size() == start.size() || w.name.find_first_not_of("0123456789", start.size()) != std::string::npos) return false;
                double a0 = 0.0, c0 = 0.0, a1 = 0.0, c1 = 0.0;
                const double reach = 16.0; // (a pool at its end lies a little past it)
                return world::water_bounds(w, a0, c0, a1, c1) && a0 <= x1 + reach && x0 - reach <= a1 && c0 <= z1 + reach && z0 - reach <= c1;
            });
        }
    }
    // Moved with its bed, the water it held is not poured out over the ground put back: the live water starts from
    // the new shape (the undo and redo of it are let go of by the frame, as any).
    if (bed_left && find(waters, name) != nullptr && m_state.water_wake != nullptr) {
        m_state.water_wake->let_go(m_state.scene);
    }
    if (!m_joins && m_tiles_changed == 0 && waters == waters_base) { // (nothing to undo)
        under() = std::move(m_under_left);
        return std::nullopt;
    }
    // Ground dug again just as the last run left it is that ground still: nothing that follows it (meshes, physics,
    // plants) is made again, so a point dragged on a long river costs what is near it.
    for (const auto& [k, left] : m_left) {
        const Terrain::Heights* h = t.find(cell_of(k));
        if (h != nullptr && same(*h, left.heights)) t.restore(cell_of(k), left.heights, left.version);
    }
    if (!m_joins) {
        m_step = std::make_shared<Step>();
        m_step->group = context.merge_group();
        m_step->old_name = m_name;
        m_step->waters_before = waters_base;
        m_step->under_before = std::move(m_under_left);
        context.record(scene_change(
            m_state,
            [this, step = m_step, scene = m_state.scene_generation] {
                step->undone = true;
                put_back(step->before);
                m_state.scene.water = step->waters_before;
                m_unders[scene] = step->under_before;
            },
            [this, step = m_step, scene = m_state.scene_generation] {
                step->undone = false;
                put_back(step->after);
                m_state.scene.water = step->waters_after;
                m_unders[scene] = step->under_after;
            }));
    }
    for (auto& [k, base] : m_base) {
        if (!same(*t.find(cell_of(k)), base.heights)) m_step->before.try_emplace(k, std::move(base));
    }
    m_step->after = tiles_of(m_step->before);
    m_step->waters_after = waters;
    m_step->under_after = under();
    m_step->name = name;
    m_base.clear();
    m_ground.clear();
    m_left.clear();
    m_waters_left.clear();
    m_under_left.clear();
    return std::nullopt;
}

std::span<const WaterPreset> water_presets() { return k_presets; }

const WaterPreset* water_preset(std::string_view name) {
    for (const WaterPreset& p : k_presets) {
        if (name == p.name) return &p;
    }
    return nullptr;
}

const WaterPreset* water_preset_of(const Water& w) {
    for (const WaterPreset& p : k_presets) {
        if (w.color == p.color && w.absorption == p.absorption && w.turbidity == p.turbidity && w.waves == p.waves) return &p;
    }
    return nullptr;
}

Json water_look_args(const WaterPreset& p, WaterKind kind) {
    Json j = {{"color", triple(p.color)}, {"absorption", triple(p.absorption)}, {"turbidity", p.turbidity}, {"waves", p.waves}};
    if (kind == WaterKind::river && p.kind == WaterKind::river) j["flow"] = p.flow;
    if (kind == WaterKind::lake) j["lilies"] = p.lilies;
    if (kind == WaterKind::sea && p.kind == WaterKind::sea) j["tide"] = p.tide;
    return j;
}

void register_water_place_commands(ai::CommandRegistry& registry, EditorState& state, const std::shared_ptr<WaterShaping>& shaping) {
    const Json name = {{"type", "string"}, {"minLength", 1}, {"maxLength", 256}};
    Json names = Json::array();
    std::string looks;
    for (const WaterPreset& p : k_presets) {
        names.push_back(p.name);
        looks += std::string(looks.empty() ? "" : "; ") + p.name + " (" + std::string(world::water_kind_name(p.kind)) + "): " + p.about;
    }
    const Json depth = number(0.1, world::k_most_water_bed, "Metres of water at its deepest. Default by its width.");

    add(registry, state,
        {"place_water",
         "Puts new water down on the ground, ready as it is: a lake round (x, z), a river that starts there and runs down the "
         "ground, or the sea with its shore at that height (one a scene). It takes its level from the ground and digs its bed "
         "and banks into it (`dig` false: the ground stays, as with create_water). `preset` is its look, and what is put down "
         "when no `kind` is given: " + looks + " One undo step.",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "x", "z"}},
              {"properties",
               {{"name", name},
                {"kind", {{"enum", {"lake", "river", "sea"}}}},
                {"preset", {{"enum", names}}},
                {"x", {{"type", "number"}}},
                {"z", {{"type", "number"}}},
                {"size", number(4, 4000, "A lake's width, a river's length, metres. Default the preset's.")},
                {"width", number(0.5, 2000, "A river's width on the whole, metres: a ready-made one is a fifth broader and narrower along its course, and its source narrower. Default the preset's.")},
                {"depth", depth},
                {"dig", {{"type", "boolean"}, {"description", "Default true."}}}}}},
         false,
         [&state, shaping](const Json& args, CommandContext& context) {
             Waters& waters = state.scene.water;
             const Terrain& t = state.scene.terrain;
             if (waters.size() >= world::k_max_waters) {
                 return CommandResult::failure("a scene has at most " + std::to_string(world::k_max_waters) + " bodies of water");
             }
             Water w;
             w.name = args["name"].get<std::string>();
             if (find(waters, w.name) != nullptr) return CommandResult::failure("there is water named \"" + w.name + "\" already");
             const WaterPreset* preset = args.contains("preset") ? water_preset(args["preset"].get<std::string>()) : nullptr;
             if (args.contains("kind")) {
                 w.kind = world::water_kind_from_name(args["kind"].get<std::string>()).value_or(WaterKind::lake);
             } else if (preset != nullptr) {
                 w.kind = preset->kind;
             }
             // (No preset, or one of another kind: the first of its kind has the sizes.)
             const WaterPreset* sizes = preset;
             for (const WaterPreset& p : k_presets) {
                 if (sizes == nullptr || sizes->kind != w.kind) sizes = p.kind == w.kind ? &p : nullptr;
             }
             if (preset != nullptr) {
                 w.color = preset->color;
                 w.absorption = preset->absorption;
                 w.turbidity = preset->turbidity;
                 w.waves = preset->waves;
                 if (w.kind == WaterKind::lake) w.lilies = preset->lilies;
                 if (w.kind == WaterKind::sea) w.tide = preset->tide;
             }
             if (w.kind == WaterKind::river) w.flow = sizes->flow;
             const double x = args["x"].get<double>(), z = args["z"].get<double>();
             const double size = args.value("size", static_cast<double>(sizes->size));
             const auto level = static_cast<float>(ground_at(t, x, z)) - world::k_water_bed_under;
             if (w.kind == WaterKind::sea) {
                 for (const Water& o : waters) {
                     if (o.kind == WaterKind::sea) {
                         return CommandResult::failure("there is a sea already (\"" + o.name + "\"): a scene has one, set_water changes its level");
                     }
                 }
                 w.level = level;
             } else if (w.kind == WaterKind::river) {
                 // (A ready-made river's own fall: a broad one put on a hillside ran white from end to end, PC water_place1.)
                 const double fall = preset != nullptr && preset->kind == WaterKind::river ? static_cast<double>(preset->fall) : 0.0;
                 w.path = new_path(t, x, z, size, args.value("width", sizes->width), level, fall);
                 if (fall > 0.0) { // (a ready-made river's bends are curves, its banks no two lines)
                     const std::vector<RiverPoint> once = rounded(w.path);
                     w.path = rounded(once);
                     vary_widths(w.path, 1.5 * t.spacing());
                     // (One so big that its bed, dug a stretch at a time, is too much ground: with fewer.)
                     if (args.value("dig", true) && !shaping->can_dig(w)) {
                         w.path = once;
                         vary_widths(w.path, 1.5 * t.spacing());
                     }
                 }
                 world::lay_river(t, w.path);
                 ease_fall(w.path, fall);
             } else {
                 w.outline = new_shore(x, z, size);
                 w.level = world::lay_lake(t, w.outline).value_or(level);
             }
             if (const auto bad = world::check_water(w)) return CommandResult::failure(*bad);
             if (args.value("dig", true) && w.kind != WaterKind::sea) {
                 const bool usual = args.contains("size") || args.contains("width") || sizes != preset;
                 w.bed_depth = args.value("depth", usual ? usual_bed_depth(w) : sizes->depth);
             }
             shaping->begin(context, w.name);
             if (const auto bad = shaping->finish(context, w)) return CommandResult::failure(*bad);
             return CommandResult::success(answer(w, *shaping));
         }});

    add(registry, state,
        {"edit_water_points",
         "Moves, adds or takes out a point of a river's path or a lake's shore, or shifts all of it: `op` move (`point` to "
         "x, z, a river's also to a `width` or a `level`), insert (a new one after `point`, at x, z), remove (`point`) or shift (everything by x, z metres); "
         "or rounds a river's bends: `op` round (each corner cut into two of half the turn, its levels as they are along its stretches; the ends stay, and so do a waterfall's lip and foot and corners beside stretches shorter than a third of its width or so; refused when none is left to cut) or a lake's corners (its level kept), or makes all of it broader or narrower: `op` widen to a mean `width`, every point by the same share. The water "
         "takes its level from the ground there (a river's point between its neighbours', so it never runs uphill; a lake's "
         "stays, but shifted, by 0 too, it is laid anew) and its bed is dug again, the ground it lay in put back (`dig` false: the ground and the levels stay as they are, its old bed too, and it keeps none from then on). Calls "
         "in one merge group are one undo step. Not for the ground "
         "recipe's own rivers (set_ground_recipe moves those).",
         Json{{"type", "object"},
              {"additionalProperties", false},
              {"required", {"name", "op"}},
              {"properties",
               {{"name", name},
                {"op", {{"enum", {"move", "insert", "remove", "shift", "round", "widen"}}}},
                {"point", {{"type", "integer"}, {"minimum", 0}, {"maximum", world::k_max_water_points}}},
                {"x", {{"type", "number"}}},
                {"z", {{"type", "number"}}},
                {"width", number(0.5, 2000, "move or insert, a river: its width at the point, metres. widen: its mean width from end to end.")},
                {"level", number(-world::k_max_terrain_height, world::k_max_terrain_height,
                                 "move or insert, a river: the water's height at the point, in place of the ground's.")},
                {"depth", depth},
                {"dig", {{"type", "boolean"}, {"description", "Default true."}}}}}},
         false,
         [&state, shaping](const Json& args, CommandContext& context) {
             Waters& waters = state.scene.water;
             Water* now = find(waters, args["name"].get<std::string>());
             if (now == nullptr) return CommandResult::failure("no water named \"" + args["name"].get<std::string>() + "\"");
             if (now->from_recipe) return CommandResult::failure("\"" + now->name + "\" is made by the ground recipe: set_ground_recipe moves it");
             if (now->kind == WaterKind::sea) return CommandResult::failure("a sea has no points: it is everywhere");
             const std::string op = args["op"].get<std::string>();
             const bool river = now->kind == WaterKind::river;
             const usize count = river ? now->path.size() : now->outline.size();
             const usize point = args.value("point", usize{0});
             const bool whole = op == "shift" || op == "round" || op == "widen";
             if (op == "widen" && (!river || !args.contains("width") || args.contains("level"))) return CommandResult::failure("widen makes a river `width` metres wide");
             if (op == "round" && !river && !shore_rounds(now->outline)) {
                 return CommandResult::failure("\"" + now->name + "\" has no corner left to round: cut again it would look the same");
             }
             if (op == "round" && river && rounded(now->path).size() == count) {
                 return CommandResult::failure(count < 3 ? "a river of 2 points has no bend to round"
                                                         : "\"" + now->name + "\" has no bend left to round: its stretches are too short for its width to show it, or waterfalls");
             }
             if (!whole && (!args.contains("point") || point >= count)) {
                 return CommandResult::failure("`point` is 0 to " + std::to_string(count - 1) + " of \"" + now->name + "\"");
             }
             const bool placed = args.contains("x") && args.contains("z");
             const bool valued = args.contains("width") || args.contains("level");
             if (valued && op != "widen" && (!river || (op != "move" && op != "insert"))) {
                 return CommandResult::failure("width and level are a river's point's, for move and insert");
             }
             if (op != "remove" && op != "round" && op != "widen" && !placed && !(op == "move" && valued && !args.contains("x") && !args.contains("z"))) {
                 return CommandResult::failure("x and z are needed to " + op);
             }
             const double x = args.value("x", 0.0), z = args.value("z", 0.0);
             Water w = *now;
             if (op == "round") {
                 if (river) w.path = rounded(w.path);
                 else w.outline = rounded_shore(w.outline);
                 if (args.value("dig", true) && !shaping->can_dig(w) && shaping->can_dig(*now)) {
                     return CommandResult::failure("\"" + w.name + "\" is as round as its bed can be dug: rounder is too many points for so much ground");
                 }
             } else if (op == "widen") {
                 // (Every point by the same share: broader and narrower where it was.)
                 const float mean = river_width(w), wide = args["width"].get<float>();
                 for (RiverPoint& p : w.path) p.width = mean > 0.0f ? std::clamp(p.width * (wide / mean), 0.5f, 2000.0f) : wide;
             } else if (op == "remove") {
                 if (count <= (river ? usize{2} : usize{3})) {
                     return CommandResult::failure(river ? "a river needs 2 points" : "a lake needs 3 points");
                 }
                 if (river) {
                     w.path.erase(w.path.begin() + static_cast<std::ptrdiff_t>(point));
                 } else {
                     w.outline.erase(w.outline.begin() + static_cast<std::ptrdiff_t>(point));
                 }
             } else if (op == "insert") {
                 if (river) {
                     RiverPoint p = w.path[point];
                     if (point + 1 < count) {
                         const RiverPoint& next = w.path[point + 1];
                         p.width = 0.5f * (p.width + next.width);
                         p.level = 0.5f * (p.level + next.level);
                     }
                     p.x = x;
                     p.z = z;
                     w.path.insert(w.path.begin() + static_cast<std::ptrdiff_t>(point) + 1, p);
                 } else {
                     w.outline.insert(w.outline.begin() + static_cast<std::ptrdiff_t>(point) + 1, WaterPoint{x, z});
                 }
             } else if (op == "move") {
                 if (river) {
                     if (placed) {
                         w.path[point].x = x;
                         w.path[point].z = z;
                     }
                 } else {
                     w.outline[point] = {x, z};
                 }
             } else {
                 for (RiverPoint& p : w.path) p.x += x, p.z += z;
                 for (WaterPoint& p : w.outline) p.x += x, p.z += z;
             }
             if (valued && op != "widen") {
                 RiverPoint& p = w.path[op == "insert" ? point + 1 : point];
                 p.width = args.value("width", p.width);
                 p.level = args.value("level", p.level);
             }
             if (const auto bad = world::check_water(w)) return CommandResult::failure(*bad);
             if (const auto bad = world::check_lake_shore(w)) return CommandResult::failure(*bad);
             shaping->begin(context, w.name);
             if (!args.value("dig", true)) {
                 w.bed_depth = 0.0f;
             } else {
                 w.bed_depth = args.value("depth", w.bed_depth > 0.0f ? w.bed_depth : usual_bed_depth(w));
                 shaping->uncover();
                 const Terrain& t = state.scene.terrain;
                 if (op == "round" || op == "widen") {
                     // (Its levels are its own, along its stretches: one set by hand stays, a waterfall's too.)
                 } else if (whole) {
                     if (river) {
                         // (Laid anew it keeps its kind's fall: moved whole, or fitted to the ground again, a broad
                         // river would else take the hillside's and run white.)
                         world::lay_river(t, w.path);
                         ease_fall(w.path, kept_fall(w));
                     } else {
                         w.level = world::lay_lake(t, w.outline).value_or(w.level);
                     }
                 } else if (river && placed && op != "remove" && !args.contains("level")) {
                     const usize at = op == "insert" ? point + 1 : point;
                     w.path[at].level = world::lay_river_point(t, w.path, at);
                     if (const double fall = kept_fall(w); fall > 0.0 && at + 1 < w.path.size()) {
                         w.path[at].level = eased(w.path[at], w.path[at + 1], fall);
                     }
                 }
             }
             if (const auto bad = shaping->finish(context, w)) return CommandResult::failure(*bad);
             return CommandResult::success(answer(w, *shaping));
         }});
}

} // namespace giant::editor
