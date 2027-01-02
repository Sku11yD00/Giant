#include "footprint_trail.h"

#include "animation_state.h"
#include "growth_state.h"

#include "giant/anim/motion.h"

#include <initializer_list>

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::editor {

namespace {

constexpr float k_widest_sole_gap = 0.06f; // metres between a sole's rows of points filled at most
constexpr u32 k_picture_finer = 2;          // a print's picture: texels a cell of its stamp, each way
constexpr int k_sole_grid = 96;            // cells a side its heights are filled on at most

float in_range(float v, float lo, float hi, float fallback) { return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback; }

// The sole laid flat: its tilt as it came down (heel first, or on its toes) taken out, its own
// relief (arch, toes, heel) kept. A person's print is a centimetre or two deep and the whole sole
// rolls over it in a step; pressed as posed, only the few centimetres of its lowest edge within
// that depth showed (a heel's or a toe's sliver).
PosedSole level_sole(PosedSole sole) {
    // Least squares: y = a + b x + c z through its points (about their mean).
    const usize n = sole.points.size();
    if (n < 4) return sole;
    double mx = 0.0, my = 0.0, mz = 0.0;
    for (const Vec3& p : sole.points) {
        mx += p.x;
        my += p.y;
        mz += p.z;
    }
    mx /= static_cast<double>(n);
    my /= static_cast<double>(n);
    mz /= static_cast<double>(n);
    double xx = 0.0, xz = 0.0, zz = 0.0, xy = 0.0, zy = 0.0;
    for (const Vec3& p : sole.points) {
        const double x = p.x - mx, y = p.y - my, z = p.z - mz;
        xx += x * x;
        xz += x * z;
        zz += z * z;
        xy += x * y;
        zy += z * y;
    }
    const double det = xx * zz - xz * xz;
    if (!(std::fabs(det) > 1e-12) || !std::isfinite(det)) return sole;
    const double b = (xy * zz - zy * xz) / det, c = (zy * xx - xy * xz) / det;
    if (!std::isfinite(b) || !std::isfinite(c)) return sole;
    for (Vec3& p : sole.points) p.y = static_cast<float>(p.y - b * (p.x - mx) - c * (p.z - mz));
    return sole;
}

// The sole as a person's print takes it, `sink` metres deep: laid flat (level_sole); its relief
// squeezed into half the depth (a sole curves up at heel and toes more than a print is deep, and
// soft ground takes all of it as the foot rolls through the step: pressed as it stands, only its
// middle showed); and the gaps between its points filled (a coarse mesh's sole is rows of points:
// each fell in one cell of the finer picture, pits with level ground between, and a band left
// unpressed across the print wherever two rows stood far apart).
PosedSole print_sole(const PosedSole& posed, float sink) {
    PosedSole sole = level_sole(posed);
    const usize n = sole.points.size();
    if (n < 4 || !(sink > 0.0f)) return sole;
    // Relief: the 90th of its heights over its lowest, squeezed into half the depth.
    std::vector<float> rise(n);
    float low = std::numeric_limits<float>::max();
    for (const Vec3& p : sole.points) low = std::min(low, p.y);
    for (usize k = 0; k < n; ++k) rise[k] = sole.points[k].y - low;
    const usize at = n * 9 / 10;
    std::nth_element(rise.begin(), rise.begin() + static_cast<std::ptrdiff_t>(at), rise.end());
    const float high = rise[at];
    if (high > 0.5f * sink && std::isfinite(high)) {
        const float squeeze = 0.5f * sink / high;
        for (Vec3& p : sole.points) p.y = low + (p.y - low) * squeeze;
    }
    // Spacing: the median distance to the nearest other point (of up to 64 points, every so many),
    // and the gaps: how far the next point lies along each of the four ways (a mesh's rings of
    // vertices stand close round a ring and far from the next ring: the nearest point tells nothing
    // of that), the widest of them a point, and of those the 90th.
    const usize step = std::max<usize>(1, n / 64);
    std::vector<float> nearest, gaps;
    for (usize i = 0; i < n; i += step) {
        float best = std::numeric_limits<float>::max();
        float way[4] = {best, best, best, best};
        for (usize j = 0; j < n; ++j) {
            if (j == i) continue;
            const float dx = sole.points[j].x - sole.points[i].x, dz = sole.points[j].z - sole.points[i].z;
            const float d = dx * dx + dz * dz;
            if (!(d > 1e-12f)) continue;
            best = std::min(best, d);
            const usize q = std::fabs(dx) > std::fabs(dz) ? (dx > 0.0f ? 0u : 1u) : (dz > 0.0f ? 2u : 3u);
            way[q] = std::min(way[q], d);
        }
        if (best < std::numeric_limits<float>::max()) nearest.push_back(std::sqrt(best));
        float widest = 0.0f;
        for (const float w : way) {
            if (w < std::numeric_limits<float>::max()) widest = std::max(widest, std::sqrt(w));
        }
        if (widest > 0.0f) gaps.push_back(widest);
    }
    if (nearest.empty() || gaps.empty()) return sole;
    std::nth_element(nearest.begin(), nearest.begin() + static_cast<std::ptrdiff_t>(nearest.size() / 2), nearest.end());
    const float spacing = nearest[nearest.size() / 2];
    // Filled when the points stand further apart than the picture's cells (as press_sole lays it).
    if (!(spacing > 0.75f * sole.cell) || !std::isfinite(spacing)) return sole;
    const usize wide = gaps.size() * 9 / 10;
    std::nth_element(gaps.begin(), gaps.begin() + static_cast<std::ptrdiff_t>(wide), gaps.end());
    const float gap = std::min(std::max(gaps[wide], spacing), k_widest_sole_gap);
    // Its heights on a grid of the picture's cells (the lowest point in each; none: nothing there).
    float x0 = std::numeric_limits<float>::max(), z0 = x0, x1 = -x0, z1 = -x0;
    for (const Vec3& p : sole.points) {
        x0 = std::min(x0, p.x);
        x1 = std::max(x1, p.x);
        z0 = std::min(z0, p.z);
        z1 = std::max(z1, p.z);
    }
    const float across = std::max(x1 - x0, z1 - z0);
    if (!(across > 0.0f) || !std::isfinite(across)) return sole;
    const float g = std::max({sole.cell, across / static_cast<float>(k_sole_grid - 1), 1e-4f});
    const int w = static_cast<int>((x1 - x0) / g) + 1, h = static_cast<int>((z1 - z0) / g) + 1;
    const int reach = std::clamp(static_cast<int>(std::ceil(0.5f * gap / g)), 1, k_sole_grid / 4);
    const float none = std::numeric_limits<float>::max();
    std::vector<float> height(static_cast<usize>(w * h), none), row(static_cast<usize>(w * h), none);
    for (const Vec3& p : sole.points) {
        const int cx = std::clamp(static_cast<int>((p.x - x0) / g), 0, w - 1), cz = std::clamp(static_cast<int>((p.z - z0) / g), 0, h - 1);
        float& lowest_here = height[static_cast<usize>(cz * w + cx)];
        lowest_here = std::min(lowest_here, p.y);
    }
    // Opened: each cell the lowest within `reach` cells (the points spread over the gaps), then the
    // highest of those within `reach` (the outline drawn back in to where it was). What is narrower
    // than the gaps and stands above the sole round it goes: the unpressed bands between a coarse
    // mesh's rings, and the points up a foot's sides. An arch, wider than the gaps, stays.
    const auto pass = [&](bool lowest) {
        for (int z = 0; z < h; ++z) {
            for (int x = 0; x < w; ++x) {
                float v = lowest ? none : -none;
                for (int k = -reach; k <= reach; ++k) {
                    const int px = x + k;
                    const float there = px < 0 || px >= w ? none : height[static_cast<usize>(z * w + px)];
                    v = lowest ? std::min(v, there) : std::max(v, there);
                }
                row[static_cast<usize>(z * w + x)] = v;
            }
        }
        for (int z = 0; z < h; ++z) {
            for (int x = 0; x < w; ++x) {
                float v = lowest ? none : -none;
                for (int k = -reach; k <= reach; ++k) {
                    const int pz = z + k;
                    const float there = pz < 0 || pz >= h ? none : row[static_cast<usize>(pz * w + x)];
                    v = lowest ? std::min(v, there) : std::max(v, there);
                }
                height[static_cast<usize>(z * w + x)] = v;
            }
        }
    };
    pass(true);
    pass(false);
    std::vector<Vec3> filled;
    filled.reserve(static_cast<usize>(w * h));
    for (int z = 0; z < h; ++z) {
        for (int x = 0; x < w; ++x) {
            const float v = height[static_cast<usize>(z * w + x)];
            if (v < none) filled.push_back(Vec3{x0 + (static_cast<float>(x) + 0.5f) * g, v, z0 + (static_cast<float>(z) + 0.5f) * g});
        }
    }
    if (filled.size() < 4) return sole;
    sole.points = std::move(filled);
    sole.cell = g;
    return sole;
}

// The level way `forward` points (unit fx, fz), or none when it points (nearly) straight up or down.
bool level_way(const Vec3& forward, double& fx, double& fz) {
    const double x = forward.x, z = forward.z;
    const double level = std::hypot(x, z);
    const double all = std::sqrt(x * x + z * z + static_cast<double>(forward.y) * forward.y);
    if (!(level > 1e-6) || !(level > 0.1 * all)) return false;
    fx = x / level;
    fz = z / level;
    return true;
}

// The ground's slope at (x, z): its up, from its heights `step` metres round (level where there are none).
Vec3 ground_up(const world::Terrain& terrain, double x, double z, double step) {
    const auto h = [&](double px, double pz, double fallback) { return terrain.height_at(px, pz).value_or(fallback); };
    const double c = h(x, z, 0.0);
    const double dx = (h(x + step, z, c) - h(x - step, z, c)) / (2.0 * step);
    const double dz = (h(x, z + step, c) - h(x, z - step, c)) / (2.0 * step);
    return normalize_or_zero(Vec3{static_cast<float>(-dx), 1.0f, static_cast<float>(-dz)});
}

} // namespace

void FootprintTrail::set_settings(const Settings& settings) {
    Settings s = settings;
    s.depth = in_range(s.depth, 0.0f, 0.5f, 0.015f);
    s.reach = in_range(s.reach, 5.0f, 150.0f, 30.0f);
    s.most = std::min<u32>(s.most, 4096);
    m_settings = s;
    if (!m_settings.on) {
        clear();
        return;
    }
    trim();
}

PosedSole FootprintTrail::shoe(const DVec3& feet, const Vec3& forward, bool left) {
    PosedSole out;
    out.origin = feet;
    out.cell = 0.01f;
    double fx = 1.0, fz = 0.0;
    if (!level_way(forward, fx, fz)) {
        fx = 1.0;
        fz = 0.0;
    }
    out.forward = Vec3{static_cast<float>(fx), 0.0f, static_cast<float>(fz)};
    // A shoe's outline: its heel 6 cm wide, its waist 7, its ball 10, rounding off at the toe; the waist's
    // inner side lifted 6 mm (the arch).
    for (int i = 0; i <= 26; ++i) {
        const float u = 0.01f * static_cast<float>(i); // from the heel
        const float t = u / 0.26f;
        float half = t < 0.2f ? 0.03f + 0.005f * std::sqrt(t / 0.2f)
                              : (t < 0.45f ? 0.035f : (t < 0.75f ? 0.035f + 0.015f * (t - 0.45f) / 0.3f : 0.05f * std::sqrt(std::max(0.0f, 1.0f - std::pow((t - 0.75f) / 0.25f, 2.0f)))));
        half = std::max(half, 0.012f);
        for (float v = -half; v <= half + 1e-4f; v += 0.01f) {
            // (Across is toward its right: a left foot's inner side.)
            const float inner = left ? v : -v;
            const float lift = (t > 0.3f && t < 0.6f && inner > 0.0f) ? 0.006f * (inner / half) : 0.0f;
            const double along = static_cast<double>(u) - 0.13;
            out.points.push_back(Vec3{static_cast<float>(fx * along - fz * v), lift, static_cast<float>(fz * along + fx * v)});
        }
    }
    return out;
}

void FootprintTrail::clear() {
    m_prints.clear();
    m_print_look.clear();
    m_waiting.clear();
    m_tracked.clear();
    m_player_last.reset();
    m_player_walked = 0.0;
    m_player_left = true;
    for (Look& l : m_looks) l.users = 0;
}

void FootprintTrail::drop_unheld_looks() {
    // (Called with no prints: no index into m_looks is held.) A picture whose file nothing else
    // holds any more (another scene's character) goes, and its file with it.
    std::erase_if(m_looks, [this](const Look& l) {
        if (l.file == nullptr || l.file.use_count() > 1) return false;
        if (drop_texture && l.texture != render::k_no_texture) drop_texture(l.texture);
        return true;
    });
}

usize FootprintTrail::most_now() const {
    if (!m_settings.on) return 0;
    switch (m_level) {
    case render::GraphicsQuality::low: return m_settings.most / 4;
    case render::GraphicsQuality::medium: return m_settings.most / 2;
    default: return m_settings.most;
    }
}

float FootprintTrail::reach_now() const {
    switch (m_level) {
    case render::GraphicsQuality::low: return std::max(5.0f, m_settings.reach * 0.5f);
    case render::GraphicsQuality::medium: return std::max(5.0f, m_settings.reach * 0.75f);
    default: return m_settings.reach;
    }
}

void FootprintTrail::trim() {
    const usize most = most_now();
    while (m_prints.size() > most) {
        Look& l = m_looks[m_print_look.front()];
        if (l.users > 0) --l.users;
        m_prints.pop_front();
        m_print_look.pop_front();
    }
}

void FootprintTrail::cull(const DVec3& eye) {
    const double reach = static_cast<double>(reach_now());
    usize kept = 0;
    for (usize k = 0; k < m_prints.size(); ++k) {
        const DVec3 d = m_prints[k].position - eye;
        if (d.x * d.x + d.y * d.y + d.z * d.z > reach * reach) {
            Look& l = m_looks[m_print_look[k]];
            if (l.users > 0) --l.users;
            continue;
        }
        m_prints[kept] = m_prints[k];
        m_print_look[kept] = m_print_look[k];
        ++kept;
    }
    m_prints.resize(kept);
    m_print_look.resize(kept);
}

void FootprintTrail::push(const render::Decal& decal, usize look) {
    m_prints.push_back(decal);
    m_print_look.push_back(look);
    ++m_looks[look].users;
    ++m_made;
    trim();
}

void FootprintTrail::make_pictures() {
    if (!make_texture) return;
    for (Look& l : m_looks) {
        if (l.bytes.empty()) continue;
        l.texture = make_texture(l.desc, l.bytes);
        l.bytes = {};
        if (l.texture != render::k_no_texture) ++m_pictures_made;
    }
}

void FootprintTrail::decals(std::vector<render::Decal>& out) const {
    for (usize k = 0; k < m_prints.size(); ++k) {
        const Look& l = m_looks[m_print_look[k]];
        if (l.texture == render::k_no_texture) continue;
        render::Decal d = m_prints[k];
        d.height_map = l.texture;
        d.reach = reach_now();
        out.push_back(d);
    }
}

FootprintTrail::Look* FootprintTrail::look_for(const PosedSole& posed, const Key& key, const std::shared_ptr<const void>& file,
                                               float soften, bool& waits) {
    waits = false;
    for (Look& l : m_looks) {
        if (l.key == key && l.file == file) {
            l.used = m_frame;
            return &l;
        }
    }
    if (!make_texture) return nullptr;
    // Room: the picture no print uses that was used longest ago goes.
    usize slot = m_looks.size();
    if (m_looks.size() >= k_max_looks) {
        u64 oldest = std::numeric_limits<u64>::max();
        for (usize k = 0; k < m_looks.size(); ++k) {
            if (m_looks[k].users == 0 && m_looks[k].used < oldest) {
                oldest = m_looks[k].used;
                slot = k;
            }
        }
        if (slot == m_looks.size()) return nullptr;
    }
    if (m_pictures_this_frame >= 1) { // (one a frame)
        waits = true;
        return nullptr;
    }
    ++m_pictures_this_frame;
    // Pressed at its step's depth, no rim (a picture only sinks), its edge slumped as the ground's.
    const float step_sink = posed.cell * static_cast<float>(std::exp2(0.5 * key.sink_step));
    // (Its edge slumped a little at least: a coarse mesh's sole is ragged cell to cell.)
    const world::GroundGive flat{1.0f, 0.0f, std::max(soften, k_least_soften)};
    const std::optional<world::Dent> dent = press_sole(print_sole(posed, step_sink), step_sink, flat, 0.0);
    if (!dent || dent->stamp == nullptr || !(dent->depth > 0.0f)) return nullptr;
    const world::DentStamp& stamp = *dent->stamp;
    Look look;
    look.key = key;
    look.file = file;
    // The picture: the stamp's cells twice as fine each way, through a smooth curve (a cubic
    // B-spline: a wall is two or three of the stamp's cells wide, and drawn straight from cell to
    // cell it was lit in flat bands, a facet a cell).
    // (A stamp already past half the most a side: as it is, its cells are fine.)
    const u32 finer = std::max(stamp.along, stamp.across) * k_picture_finer <= k_max_print_side ? k_picture_finer : 1u;
    const u32 wide = stamp.along * finer, tall = stamp.across * finer;
    look.desc.width = wide;
    look.desc.height = tall;
    look.desc.format = rhi::Format::rgba8_unorm;
    look.desc.mips = rhi::full_mip_count(wide, tall);
    look.desc.name = "footprint";
    // Black the deepest, white level with the ground (Decal::height_surface 1), each level the
    // last's 2 by 2 averaged (a far print is calm, not sparkling).
    look.bytes.assign(static_cast<usize>(rhi::texture_bytes(look.desc)), 255);
    std::vector<float> share(stamp.offsets.size());
    for (usize k = 0; k < stamp.offsets.size(); ++k) share[k] = std::clamp(-stamp.offsets[k] / dent->depth, 0.0f, 1.0f);
    // (One way, then the other; past the stamp's edge its edge cell again.)
    const auto weights = [finer](float f, float out[4]) {
        if (finer == 1) { // (cell for cell: itself)
            out[0] = out[2] = out[3] = 0.0f;
            out[1] = 1.0f;
            return;
        }
        const float g = 1.0f - f;
        out[0] = g * g * g / 6.0f;
        out[1] = (3.0f * f * f * f - 6.0f * f * f + 4.0f) / 6.0f;
        out[2] = (3.0f * g * g * g - 6.0f * g * g + 4.0f) / 6.0f;
        out[3] = f * f * f / 6.0f;
    };
    std::vector<float> rows(static_cast<usize>(wide) * stamp.across);
    for (u32 y = 0; y < stamp.across; ++y) {
        for (u32 x = 0; x < wide; ++x) {
            const float at = (static_cast<float>(x) + 0.5f) / static_cast<float>(finer) - 0.5f;
            const float base = std::floor(at);
            float wgt[4];
            weights(at - base, wgt);
            float sum = 0.0f;
            for (int t = 0; t < 4; ++t) {
                const u32 sx = static_cast<u32>(std::clamp(static_cast<int>(base) - 1 + t, 0, static_cast<int>(stamp.along) - 1));
                sum += wgt[t] * share[static_cast<usize>(y) * stamp.along + sx];
            }
            rows[static_cast<usize>(y) * wide + x] = sum;
        }
    }
    for (u32 y = 0; y < tall; ++y) {
        const float at = (static_cast<float>(y) + 0.5f) / static_cast<float>(finer) - 0.5f;
        const float base = std::floor(at);
        float wgt[4];
        weights(at - base, wgt);
        for (u32 x = 0; x < wide; ++x) {
            float sum = 0.0f;
            for (int t = 0; t < 4; ++t) {
                const u32 sy = static_cast<u32>(std::clamp(static_cast<int>(base) - 1 + t, 0, static_cast<int>(stamp.across) - 1));
                sum += wgt[t] * rows[static_cast<usize>(sy) * wide + x];
            }
            const u8 h = static_cast<u8>(std::lround((1.0f - std::clamp(sum, 0.0f, 1.0f)) * 255.0f));
            const usize k = static_cast<usize>(y) * wide + x;
            look.bytes[4 * k] = look.bytes[4 * k + 1] = look.bytes[4 * k + 2] = h;
        }
    }
    for (u32 m = 1; m < look.desc.mips; ++m) {
        const u32 pw = std::max(wide >> (m - 1), 1u), ph = std::max(tall >> (m - 1), 1u);
        const u32 w = std::max(wide >> m, 1u), h = std::max(tall >> m, 1u);
        const u8* from = look.bytes.data() + rhi::level_offset(look.desc, m - 1);
        u8* to = look.bytes.data() + rhi::level_offset(look.desc, m);
        for (u32 y = 0; y < h; ++y) {
            for (u32 x = 0; x < w; ++x) {
                u32 sum = 0;
                for (u32 dy = 0; dy < 2; ++dy) {
                    for (u32 dx = 0; dx < 2; ++dx) sum += from[4u * (std::min(2 * y + dy, ph - 1) * pw + std::min(2 * x + dx, pw - 1))];
                }
                const u8 v = static_cast<u8>((sum + 2) / 4);
                u8* at = to + 4u * (y * w + x);
                at[0] = at[1] = at[2] = v;
            }
        }
    }
    look.along = stamp.along;
    look.across = stamp.across;
    const double cell = static_cast<double>(posed.cell);
    look.cell = stamp.cell / cell;
    look.u0 = stamp.u0 / cell;
    look.v0 = stamp.v0 / cell;
    look.used = m_frame;
    if (slot < m_looks.size()) {
        if (drop_texture && m_looks[slot].texture != render::k_no_texture) drop_texture(m_looks[slot].texture);
        m_looks[slot] = std::move(look);
        return &m_looks[slot];
    }
    m_looks.push_back(std::move(look));
    return &m_looks.back();
}

FootprintTrail::Made FootprintTrail::print(const world::Scene& scene, const PosedSole& posed, const anim::FootSole* sole,
                                           const std::shared_ptr<const void>& file, const world::Ground& weather, bool left) {
    if (most_now() == 0 || posed.points.size() < 4 || !(posed.cell > 0.0f) || !std::isfinite(posed.cell)) {
        return Made::none;
    }
    double fx = 1.0, fz = 0.0;
    if (!level_way(posed.forward, fx, fz)) return Made::none;
    const DVec3 middle = sole_middle(posed);
    if (!std::isfinite(middle.x) || !std::isfinite(middle.y) || !std::isfinite(middle.z)) return Made::none;
    // Its size: how long it is along its toes, over a person's foot.
    double lo = 1e300, hi = -1e300;
    for (const Vec3& p : posed.points) {
        const double u = p.x * fx + p.z * fz;
        lo = std::min(lo, u);
        hi = std::max(hi, u);
    }
    const double length_m = hi - lo;
    if (!(length_m > 0.0) || length_m > 50.0) return Made::none;
    // On the terrain: its lowest point at the ground there (not on a floor, a roof, in the air).
    const std::optional<double> ground = scene.terrain.height_at(middle.x, middle.z);
    if (!ground || std::fabs(middle.y - *ground) > std::max(0.15, 0.5 * length_m)) return Made::none;
    const world::GroundGive give = world::ground_give_at(scene.terrain, scene.terrain.material, middle.x, middle.z, weather.wetness, weather.snow_cover);
    const float size = static_cast<float>(length_m) / k_person_foot;
    const float g = std::isfinite(give.give) ? std::max(give.give, 0.0f) : 1.0f;
    const float sink = std::min(m_settings.depth * size * g, render::k_max_press_depth);
    if (!(sink >= k_least_sink)) return Made::none;
    const float soften = std::isfinite(give.soften) ? std::clamp(give.soften, 0.0f, 1.0f) : 0.0f;
    // One picture a sole, by how deep it sinks for its size (steps of a half power of two), how its
    // edge slumps and how long it is posed for its cell (a swelled foot, a heel landing first).
    Key key;
    key.sole = sole;
    key.left = sole == nullptr && left;
    key.sink_step = static_cast<i32>(std::lround(2.0 * std::log2(static_cast<double>(sink) / static_cast<double>(posed.cell))));
    key.soften_step = static_cast<i32>(std::lround(soften * 4.0f));
    key.length_step = static_cast<i32>(std::lround(8.0 * std::log2(length_m / static_cast<double>(posed.cell))));
    bool waits = false;
    Look* look = look_for(posed, key, file, soften, waits);
    if (look == nullptr) {
        if (waits && m_waiting.size() < k_max_waiting) {
            m_waiting.push_back({posed, sole, file, weather, left});
            return Made::waits;
        }
        ++m_dropped;
        return Made::none;
    }
    // Not where one of the last k_near_prints already lies (a foot set down again where it stood:
    // turning on the spot, shuffling, a stamp in place) does not print over itself.
    const double near = 0.25 * length_m;
    const usize from = m_prints.size() > k_near_prints ? m_prints.size() - k_near_prints : 0;
    for (usize k = from; k < m_prints.size(); ++k) {
        const DVec3& at = m_prints[k].position;
        const double dx = at.x - middle.x, dz = at.z - middle.z;
        if (dx * dx + dz * dz < near * near && std::fabs(at.y - middle.y) < length_m) return Made::none;
    }
    // Its box: the picture's grid (each texel a sample) at this sole's cell, centred where the grid is.
    const double cell = look->cell * static_cast<double>(posed.cell);
    const double uc = (look->u0 + 0.5 * static_cast<double>(look->along - 1) * look->cell) * static_cast<double>(posed.cell);
    const double vc = (look->v0 + 0.5 * static_cast<double>(look->across - 1) * look->cell) * static_cast<double>(posed.cell);
    const double cx = middle.x + uc * fx - vc * fz, cz = middle.z + uc * fz + vc * fx;
    const double cy = scene.terrain.height_at(cx, cz).value_or(*ground);
    render::Decal d;
    d.position = DVec3{cx, cy, cz};
    // Its x along the toes, z across, y up the ground's slope there.
    const Quat turn = quat_from_axis_angle({0.0f, 1.0f, 0.0f}, static_cast<float>(std::atan2(-fz, fx)));
    const Vec3 up = ground_up(scene.terrain, cx, cz, std::max(0.25, 0.5 * length_m));
    const float tilt = std::acos(std::clamp(up.y, -1.0f, 1.0f));
    const Quat lean = tilt > 1e-4f ? quat_from_axis_angle(cross(Vec3{0.0f, 1.0f, 0.0f}, up), tilt) : Quat{};
    d.rotation = normalize(lean * turn);
    // Tall enough to take the ground as drawn under it (its relief, a coarser mesh further off): it
    // takes the terrain alone, so nothing else standing in it.
    d.size = Vec3{static_cast<float>(look->along) * static_cast<float>(cell), 0.4f + 0.5f * static_cast<float>(length_m),
                  static_cast<float>(look->across) * static_cast<float>(cell)};
    d.shape = render::DecalShape::image;
    d.press = true;
    d.height_surface = 1.0f; // (its height map and reach: decals())
    d.depth = sink;
    d.softness = 0.02f;
    d.seed = static_cast<u32>(m_made);
    // Pressed ground is packed: a little darker; wet, it holds water (darker, glossier); snow packs
    // bluish and smoother.
    const float wet = std::clamp(weather.wetness, 0.0f, 1.0f);
    const float snow = std::clamp(std::max(weather.snow_cover, g >= 2.0f ? 1.0f : 0.0f), 0.0f, 1.0f);
    const float dark = 0.9f - 0.15f * wet - (g > 1.4f ? 0.05f : 0.0f);
    d.base_color = Vec3{dark, dark, dark} * (1.0f - snow) + Vec3{0.94f, 0.96f, 1.0f} * snow;
    d.roughness = (1.0f - 0.4f * wet) * (1.0f - 0.2f * snow);
    d.opacity = 1.0f;
    push(d, static_cast<usize>(look - m_looks.data()));
    return Made::printed;
}

bool FootprintTrail::land(const world::Scene& scene, const PosedSole& posed, const anim::FootSole* sole, std::shared_ptr<const void> file,
                          const world::Ground& weather, bool left) {
    return print(scene, posed, sole, file, weather, left) != Made::none;
}

void FootprintTrail::update(const world::Scene& scene, const AnimationState* animation, const GrowthState* growth,
                            const FootfallState* footfalls, const std::optional<Player>& player, const DVec3& eye,
                            const world::Ground& weather, bool simulating, u64 runs, double seconds) {
    ++m_frame;
    m_pictures_this_frame = 0;
    if (seconds > 0.0) m_follows_player = false;
    if (!simulating || scene.identity() != m_scene || runs != m_run) {
        const bool other_scene = scene.identity() != m_scene;
        clear();
        if (other_scene) drop_unheld_looks();
        m_scene = scene.identity();
        m_run = runs;
        if (!simulating) return;
    }
    if (!m_settings.on) {
        clear();
        return;
    }
    if (m_frame % k_cull_frames == 0) cull(eye);
    if (!(seconds > 0.0)) return; // (the game's time stands still: the feet stand as they were)
    // Those waiting for their picture first, in turn (one picture a frame).
    for (usize n = m_waiting.size(); n > 0 && m_pictures_this_frame == 0; --n) {
        Waiting w = std::move(m_waiting.front());
        m_waiting.pop_front();
        print(scene, w.posed, w.sole, w.file, w.weather, w.left);
    }
    const double reach = static_cast<double>(reach_now());
    const double reach2 = reach * reach;
    for (auto& [id, t] : m_tracked) t.seen = false;
    // The player's figure puts its own feet down (posed, with its soles), near or far.
    bool figure_walks = false;
    if (player && player->figure != 0 && animation != nullptr) {
        const AnimationState::Animated* f = animation->find(player->figure);
        figure_walks = f != nullptr && f->skinned != nullptr && f->posed && !f->held_pose && !f->skinned->soles.empty();
    }
    if (animation != nullptr) {
        for (const auto& [id, owned] : animation->all()) {
            const AnimationState::Animated& a = *owned;
            if (a.skinned == nullptr || !a.posed || a.held_pose || a.skinned->soles.empty()) continue;
            // (Where it is drawn: a walker's or a body's pose, not where the scene still has it.)
            const world::Transform* moved = drawn_pose(drawn, id);
            const world::Transform& at = moved != nullptr ? *moved : a.at;
            const DVec3 d = at.position - eye;
            if (!(d.x * d.x + d.y * d.y + d.z * d.z <= reach2)) continue;
            Tracked& t = m_tracked[id];
            t.seen = true;
            if (t.file.get() != a.skinned.get()) {
                const anim::MotionJoints joints = anim::find_motion_joints(a.skinned->skeleton);
                t.file = a.skinned;
                t.joints = joints.left_foot != anim::k_no_joint && joints.right_foot != anim::k_no_joint;
                t.left_joint = joints.left_foot;
                t.right_joint = joints.right_foot;
                t.left_sole = t.right_sole = nullptr;
                for (const anim::FootSole& sole : a.skinned->soles) {
                    if (sole.joint == joints.left_foot) t.left_sole = &sole;
                    if (sole.joint == joints.right_foot) t.right_sole = &sole;
                }
                t.left = {};
                t.right = {};
            }
            if (!t.joints || t.left_joint >= a.model.size() || t.right_joint >= a.model.size()) continue;
            if (player && id == player->figure) m_follows_player = t.left_sole != nullptr && t.right_sole != nullptr;
            // Its feet's heights at the scene's size (its growth taken out), in its clips' own time.
            const float size = growth != nullptr ? std::max(growth->size(id), 1e-3f) : 1.0f;
            const float tall = std::fabs(at.scale.y) / size;
            const float tempo = animation->tempo_of ? animation->tempo_of(id) : 1.0f;
            for (const bool left : {true, false}) {
                const Mat4& m = a.model[left ? t.left_joint : t.right_joint];
                if (!FootfallState::put_down(left ? t.left : t.right, m.at(1, 3) * tall, static_cast<float>(seconds), tempo)) continue;
                const anim::FootSole* sole = left ? t.left_sole : t.right_sole;
                if (sole == nullptr) continue;
                const std::optional<PosedSole> posed = pose_sole(*sole, a.model, at);
                if (!posed) continue;
                if (on_player_step && player && id == player->figure) {
                    on_player_step(sole_middle(*posed), posed->forward, sole_length(*posed), left);
                }
                // The footfalls press this one into the terrain itself (grown, and wide enough to show).
                if (footfalls != nullptr && footfalls->settings().on && growth != nullptr && growth->find(id) != nullptr &&
                    size >= footfalls->settings().least_size) {
                    double fx = 1.0, fz = 0.0;
                    if (level_way(posed->forward, fx, fz)) {
                        double lo = 1e300, hi = -1e300;
                        for (const Vec3& p : posed->points) {
                            const double v = p.z * fx - p.x * fz;
                            lo = std::min(lo, v);
                            hi = std::max(hi, v);
                        }
                        if (0.5 * (hi - lo) >= scene.terrain.spacing()) continue;
                    }
                }
                print(scene, *posed, sole, t.file, weather, left);
            }
        }
    }
    std::erase_if(m_tracked, [](const auto& entry) { return !entry.second.seen; });
    // The player: a shoe's print each stride on the ground, left and right in turn, the way they walk.
    if (!player || figure_walks) {
        m_player_last.reset();
        m_player_walked = 0.0;
        return;
    }
    const DVec3 feet = player->feet;
    const DVec3 seen = feet - eye;
    m_follows_player = seen.x * seen.x + seen.y * seen.y + seen.z * seen.z <= reach2;
    if (!m_player_last) {
        m_player_last = feet;
        return;
    }
    const double dx = feet.x - m_player_last->x, dz = feet.z - m_player_last->z;
    const double moved = std::hypot(dx, dz);
    if (moved > 5.0 || !std::isfinite(moved) || !m_follows_player) {
        // (Put somewhere else: no step. Out of reach: none.)
        m_player_last = feet;
        m_player_walked = 0.0;
        return;
    }
    if (moved < 1e-4) return;
    m_player_walked += moved;
    const Vec3 way{static_cast<float>(dx / moved), 0.0f, static_cast<float>(dz / moved)};
    m_player_last = feet;
    if (m_player_walked < k_player_stride) return;
    m_player_walked = std::fmod(m_player_walked, k_player_stride);
    // (Walking toward +z, its left is toward +x, as a walker's.)
    const double aside = (m_player_left ? 1.0 : -1.0) * k_player_aside;
    const DVec3 at{feet.x + static_cast<double>(way.z) * aside, feet.y, feet.z - static_cast<double>(way.x) * aside};
    const PosedSole sole = shoe(at, way, m_player_left);
    if (on_player_step) on_player_step(at, way, sole_length(sole), m_player_left);
    print(scene, sole, nullptr, nullptr, weather, m_player_left);
    m_player_left = !m_player_left;
}

} // namespace giant::editor
