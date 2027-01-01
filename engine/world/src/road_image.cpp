#include "giant/world/road_image.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace giant::world {

namespace {

constexpr std::array<const char*, 4> k_kinds{"auto", "tile", "whole", "half"};
constexpr std::array<const char*, 3> k_ways{"auto", "up", "right"};

// Slices first to last (last not included).
struct Span {
    usize first = 0, last = 0;
    usize size() const { return last - first; }
};

template <typename Is>
Span longest(Span within, const Is& is) {
    Span best{within.first, within.first}, now{within.first, within.first};
    for (usize k = within.first; k < within.last; ++k) {
        if (is(k)) {
            now.last = k + 1;
            if (now.size() > best.size()) best = now;
        } else {
            now = {k + 1, k + 1};
        }
    }
    return best;
}

// A side the road fades out on has at least this many slices past it (fewer are a centre line's
// own strip, or an image cut a little short), or, with its other side one, any that end in nothing.
constexpr usize k_faded = 5;
// Gone at an image's very side: next to nothing. Where it fades out on both, a slow fade's last
// fifth is enough (a verge of loose earth, thin but never quite gone, as concrete roads come).
constexpr float k_gone = 0.1f, k_thin = 0.2f;

struct Opacity {
    Span solid{0, k_image_slices};
    bool starts = false, ends = false; // faded out before it, after it
    bool any() const { return starts || ends; }
};
Opacity opacity_of(const ImageProfile& p) {
    Opacity o;
    o.solid = longest({0, k_image_slices}, [&](usize k) { return p[k].alpha >= 0.5f; });
    if (o.solid.size() < k_image_slices / 4) return {}; // (leaves, a fence: no road)
    // (Gone at the very side: a picture with holes all over is no road's edge.)
    const float first = p[0].alpha, last = p[k_image_slices - 1].alpha;
    const float gone = std::max(first, last) < k_thin ? k_thin : k_gone;
    const usize before = first < gone ? o.solid.first : 0;
    const usize after = last < gone ? k_image_slices - o.solid.last : 0;
    o.starts = before >= k_faded || (before > 0 && after >= k_faded);
    o.ends = after >= k_faded || (after > 0 && before >= k_faded);
    if (!o.any()) o.solid = {0, k_image_slices};
    return o;
}
float alpha_spread(const ImageProfile& p) {
    float lo = 1.0f, hi = 0.0f;
    for (const ImageSlice& s : p) lo = std::min(lo, s.alpha), hi = std::max(hi, s.alpha);
    return hi - lo;
}
float color_spread(const ImageProfile& p) {
    Vec3 lo = p[0].color, hi = p[0].color;
    for (const ImageSlice& s : p) {
        lo = {std::min(lo.x, s.color.x), std::min(lo.y, s.color.y), std::min(lo.z, s.color.z)};
        hi = {std::max(hi.x, s.color.x), std::max(hi.y, s.color.y), std::max(hi.z, s.color.z)};
    }
    return std::max({hi.x - lo.x, hi.y - lo.y, hi.z - lo.z});
}
float middle_of(std::vector<float>& v) {
    const auto at = v.begin() + static_cast<std::ptrdiff_t>(v.size() / 2);
    std::nth_element(v.begin(), at, v.end());
    return *at;
}

// The middle value of a span's colours, each channel's own.
Vec3 usual_color(const ImageProfile& p, Span of) {
    std::vector<float> x, y, z;
    for (usize k = of.first; k < of.last; ++k) {
        x.push_back(p[k].color.x);
        y.push_back(p[k].color.y);
        z.push_back(p[k].color.z);
    }
    return {middle_of(x), middle_of(y), middle_of(z)};
}
float apart(const Vec3& a, const Vec3& b) { return std::max({std::fabs(a.x - b.x), std::fabs(a.y - b.y), std::fabs(a.z - b.z)}); }
// How far a span's colours lie from one, their mean.
float far_from(const ImageProfile& p, Span of, const Vec3& color) {
    float sum = 0.0f;
    for (usize k = of.first; k < of.last; ++k) sum += apart(p[k].color, color);
    return of.size() == 0 ? 0.0f : sum / static_cast<float>(of.size());
}

// The widest run of slices near the road's own colour: the middle value of the slices where a
// road's surface lies (`core`), so lines and verges, the fewer, do not move it.
Span bare_road(const ImageProfile& p, Span road, Span core) {
    if (core.size() == 0) return {};
    std::vector<float> off;
    const Vec3 own = usual_color(p, core);
    const auto from_own = [&](usize k) { return apart(p[k].color, own); };
    for (usize k = core.first; k < core.last; ++k) off.push_back(from_own(k));
    // (An uneven surface, as dirt's, varies along it by itself: three times its usual step. Never
    // so far that a worn line passes.)
    const float most = std::clamp(3.0f * middle_of(off), 0.03f, 0.08f);
    // (Nor where the picture is see-through: a line and the gaps in it come to the road's own grey.)
    float whole = 0.0f;
    for (usize k = core.first; k < core.last; ++k) whole = std::max(whole, p[k].alpha);
    Span bare = longest(road, [&](usize k) { return from_own(k) <= most && p[k].alpha >= 0.85f * whole; });
    if (bare.size() < 4) return {};
    // (A line's edge may lie in the slice beside it, a little of it.)
    if (bare.first > road.first) ++bare.first;
    if (bare.last < road.last) --bare.last;
    // At a crossing this part is laid back and forth across the road, mirrored each time. Where the
    // surface leans at an end (the rise beside a line, a wheel's rut) it leans the other way past
    // the turn, and the light on it steps: a band as straight as a ruler along the junction. Where
    // the picture darkens towards a line its turn shows too. Those ends are left out, a third of
    // it at most each, by three slices' mean (one alone may be a stone).
    const Vec3 middle = usual_color(p, bare);
    std::vector<float> steps;
    for (usize k = bare.first; k < bare.last; ++k) steps.push_back(apart(p[k].color, middle));
    const float even = std::max(1.5f * middle_of(steps), 0.006f);
    constexpr float k_level = 0.03f; // (its light then steps by a twentieth at most, the sun half way up)
    const usize most_cut = bare.size() / 3;
    const auto uneven = [&](usize k) {
        return std::fabs(p[k].lean + p[k + 1].lean + p[k + 2].lean) > 3.0f * k_level ||
               apart((p[k].color + p[k + 1].color + p[k + 2].color) * (1.0f / 3.0f), middle) > even;
    };
    for (usize cut = 0; cut < most_cut && bare.first > road.first && uneven(bare.first); ++cut) ++bare.first;
    for (usize cut = 0; cut < most_cut && bare.last < road.last && uneven(bare.last - 3); ++cut) --bare.last;
    return bare;
}

} // namespace

const char* road_image_kind_name(RoadImageKind kind) { return k_kinds[static_cast<usize>(kind)]; }
std::optional<RoadImageKind> road_image_kind_of(std::string_view name) {
    for (usize i = 0; i < k_kinds.size(); ++i) {
        if (name == k_kinds[i]) return static_cast<RoadImageKind>(i);
    }
    return std::nullopt;
}
const char* road_image_way_name(RoadImageWay way) { return k_ways[static_cast<usize>(way)]; }
std::optional<RoadImageWay> road_image_way_of(std::string_view name) {
    for (usize i = 0; i < k_ways.size(); ++i) {
        if (name == k_ways[i]) return static_cast<RoadImageWay>(i);
    }
    return std::nullopt;
}

RoadImageFit fit_road_image(RoadImageKind kind, RoadImageWay way, bool flipped, const ImageProfile& across, const ImageProfile& down) {
    RoadImageFit fit;
    if (kind == RoadImageKind::tile) return fit;
    const Opacity wide = opacity_of(across), tall = opacity_of(down);
    // (Along the road its opacity hardly changes, so a decal's round edge is none.)
    const bool up = wide.any() && alpha_spread(down) < 0.3f;
    const bool right = tall.any() && alpha_spread(across) < 0.3f;
    if (kind == RoadImageKind::automatic) {
        if (way == RoadImageWay::automatic ? up == right : !(way == RoadImageWay::up ? up : right)) return fit;
    }
    if (way != RoadImageWay::automatic) {
        fit.turned = way == RoadImageWay::right;
    } else {
        fit.turned = up != right ? right : color_spread(down) > color_spread(across);
    }
    fit.strip = true;
    const ImageProfile& p = fit.turned ? down : across;
    const Opacity seen = fit.turned ? (right ? tall : Opacity{}) : (up ? wide : Opacity{});
    fit.half = kind == RoadImageKind::half || (kind == RoadImageKind::automatic && seen.starts != seen.ends);
    const Span road = seen.solid;
    constexpr float k_slice = 1.0f / static_cast<float>(k_image_slices);
    // Half a road: its middle at the side it does not fade out on. Where neither tells, at the side
    // nearer its usual colour, a verge's being the other's.
    bool backward = seen.starts && !seen.ends;
    if (fit.half && seen.starts == seen.ends) {
        const auto side = [&](Span end) { return far_from(p, end, usual_color(p, road)); };
        const usize tenth = std::max(road.size() / 10, usize{1});
        backward = side({road.first, road.first + tenth}) > side({road.last - tenth, road.last}) + 0.03f;
    }
    backward = fit.half && backward != flipped;
    // (To the image's very side at a half's middle: the few see-through slices some packs keep
    // there are its centre line's.)
    fit.from = static_cast<float>(fit.half && !backward && !seen.starts ? 0 : road.first) * k_slice;
    fit.to = static_cast<float>(backward && !seen.ends ? k_image_slices : road.last) * k_slice;
    if (fit.half ? backward : flipped) std::swap(fit.from, fit.to);
    // Its surface: the middle three fifths of a whole road, a half's from its middle on.
    const usize fifth = road.size() / 5;
    Span core = road;
    if (!fit.half) {
        core = {road.first + fifth, road.last - fifth};
    } else if (backward) {
        core.first += 2 * fifth;
    } else {
        core.last -= 2 * fifth;
    }
    const Span bare = bare_road(p, road, core);
    fit.plain_from = static_cast<float>(bare.first) * k_slice;
    fit.plain_to = static_cast<float>(bare.last) * k_slice;
    return fit;
}

float road_image_length(const RoadImageFit& fit, float width, float aspect) {
    if (!fit.strip || !(width > 0.0f) || !(aspect > 0.0f)) return 0.0f;
    const float share = std::max(std::fabs(fit.to - fit.from), 0.01f);
    const float image = (fit.half ? 0.5f * width : width) / share; // metres across the whole image
    return image * (fit.turned ? aspect : 1.0f / aspect);
}

} // namespace giant::world
