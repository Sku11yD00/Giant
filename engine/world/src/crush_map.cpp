#include "giant/world/crush_map.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace giant::world {

namespace {

constexpr usize k_texels = usize{k_crush_side} * k_crush_side;

// The texel holding x (along one axis): its cell and index in it.
void texel_of(double x, i64& cell, i64& index) {
    const double t = std::floor(x / k_crush_texel);
    const i64 n = static_cast<i64>(t);
    cell = n >= 0 ? n / k_crush_side : -((-n + k_crush_side - 1) / k_crush_side);
    index = n - cell * k_crush_side;
}

bool in_i32(i64 v) { return v >= std::numeric_limits<i32>::min() && v <= std::numeric_limits<i32>::max(); }

constexpr u32 k_gone_bit = 1u << 16;

u32 wrap(u64 tick) { return static_cast<u32>(tick % k_crush_ticks) + 1; }

} // namespace

float crush_bent(u32 up, u32 now) {
    up &= 0xFFFFu;
    if (up == 0 || now == 0) return 0.0f;
    // Ticks until it is up, round the wrap (past it, or long past: standing).
    const u32 left = (up + k_crush_ticks - now) % k_crush_ticks;
    if (left > k_stand_ticks) return 0.0f;
    return static_cast<float>(left) / static_cast<float>(k_stand_ticks);
}

u32 CrushMap::now() const { return wrap(m_tick); }

CrushTile& CrushMap::tile(CellCoord cell, std::vector<CellCoord>& changed,
                          std::unordered_set<CellCoord, CellCoordHash>& seen, bool* made) {
    auto it = m_tiles.find(cell);
    if (it == m_tiles.end()) {
        if (m_tiles.size() >= k_max_crush_tiles) {
            // The one pressed longest ago goes (its foliage whole again).
            auto oldest = m_tiles.begin();
            for (auto o = m_tiles.begin(); o != m_tiles.end(); ++o) {
                if (o->second.pressed < oldest->second.pressed) oldest = o;
            }
            if (seen.insert(oldest->first).second) changed.push_back(oldest->first);
            m_bent.erase(oldest->first);
            m_tiles.erase(oldest);
        }
        CrushTile t;
        // (`made`: the caller gives it its texels, on a worker: 256 KiB each to clear.)
        if (made != nullptr) {
            *made = true;
        } else {
            t.texels.assign(k_texels, 0);
        }
        t.swept = m_tick;
        it = m_tiles.emplace(cell, std::move(t)).first;
    }
    if (seen.insert(cell).second) changed.push_back(cell);
    return it->second;
}

void CrushMap::press(const Dent& dent, double x, double z, std::vector<CellCoord>& changed, JobSystem* jobs) {
    const double reach = dent_reach(dent);
    if (!(reach > 0.0) || !std::isfinite(x) || !std::isfinite(z) || std::abs(x) > 1.0e9 || std::abs(z) > 1.0e9 ||
        !std::isfinite(dent.yaw) || !std::isfinite(dent.depth)) {
        return;
    }
    const double stretch = std::isfinite(dent.stretch) ? std::max(1.0, static_cast<double>(dent.stretch)) : 1.0;
    const double cu = std::cos(static_cast<double>(dent.yaw)), su = std::sin(static_cast<double>(dent.yaw));
    i64 cx0 = 0, ix0 = 0, cz0 = 0, iz0 = 0, cx1 = 0, ix1 = 0, cz1 = 0, iz1 = 0;
    texel_of(x - reach, cx0, ix0);
    texel_of(z - reach, cz0, iz0);
    texel_of(x + reach, cx1, ix1);
    texel_of(z + reach, cz1, iz1);
    if (!in_i32(cx0) || !in_i32(cx1) || !in_i32(cz0) || !in_i32(cz1)) return;
    // (A dent wider than k_max_crush_cells cells across leaves the foliage as it is.)
    if ((cx1 - cx0 + 1) * (cz1 - cz0 + 1) > static_cast<i64>(k_max_crush_cells)) return;
    // A texel at (tx, tz) from the dent's centre lies at e^2 = (du / a)^2 + (dv / b)^2 in the dent's
    // own measure (as dent_offset), with du = tx cu + tz su and dv = tz cu - tx su: along a row (tz
    // fixed) a quadratic in tx, so the texels of a row within any e are one run, found without
    // looking at the rest. Three runs a row: those bent at all, those bent flat (to 1.25: most of
    // them, one value each), and those torn out (the bowl's middle).
    const double a = dent.radius * stretch, b = dent.radius;
    const double ia = 1.0 / (a * a), ib = 1.0 / (b * b);
    const double p = cu * cu * ia + su * su * ib;  // tx^2's factor (> 0)
    const double q2 = 2.0 * cu * su * (ia - ib);   // tx tz's
    const double r2 = su * su * ia + cu * cu * ib; // tz^2's
    const auto e2_at = [&](i64 col, double tz) {
        const double tx = (static_cast<double>(col) + 0.5) * k_crush_texel - x;
        const double du = tx * cu + tz * su, dv = tz * cu - tx * su;
        const double ea = du / a, eb = dv / b;
        return ea * ea + eb * eb;
    };
    // Ticks until up: flat to 1.25 of the radius (the rim's crest), then less to its edge.
    const auto bend_at = [](double e2) -> u32 {
        if (e2 <= 1.5625) return k_stand_ticks;
        if (e2 >= 2.25) return 0;
        return static_cast<u32>(std::lround(k_stand_ticks * ((1.5 - std::sqrt(e2)) / 0.25)));
    };
    // Torn where the dent lowers the ground enough (dent_offset's bowl; a dent of depth below
    // zero, a mound, lowers it at its rim instead).
    const double rim = std::isfinite(dent.rim) ? std::clamp(static_cast<double>(dent.rim), 0.0, 1.0) : 0.0;
    const auto torn_at = [&](double e2) {
        if (e2 < 1.0) {
            const double qe = 1.0 - e2;
            return -static_cast<float>(-dent.depth * qe * qe) >= k_crush_gone_depth;
        }
        if (dent.depth < 0.0f && e2 < 2.25) {
            const double t = (std::sqrt(e2) - 1.25) / 0.25, bump = 1.0 - t * t;
            return -static_cast<float>(dent.depth * rim * bump * bump) >= k_crush_gone_depth;
        }
        return false;
    };
    const bool mound = dent.depth < 0.0f; // (no run of torn texels worked out: each texel asked)
    // The run of global texel columns on a row whose e^2 is under `within`, a texel wider each end
    // than the quadratic says, then drawn in to the texels `holds` is true of (so exactly those,
    // whatever the roots' rounding). first > last: none.
    const auto run = [&](double tz, double within, const auto& holds, i64& first, i64& last) {
        first = 1;
        last = 0;
        const double qq = q2 * tz, rr = r2 * tz * tz - within;
        const double disc = qq * qq - 4.0 * p * rr;
        if (!(disc >= 0.0)) return;
        const double root = std::sqrt(disc);
        const double lo = (-qq - root) / (2.0 * p) + x, hi = (-qq + root) / (2.0 * p) + x;
        i64 f = static_cast<i64>(std::floor(lo / k_crush_texel - 0.5)) - 1;
        i64 l = static_cast<i64>(std::ceil(hi / k_crush_texel - 0.5)) + 1;
        while (f <= l && !holds(e2_at(f, tz))) ++f;
        while (l >= f && !holds(e2_at(l, tz))) --l;
        if (f <= l) {
            first = f;
            last = l;
        }
    };
    struct Row {
        i64 bent0 = 1, bent1 = 0; // bent at all, or torn
        i64 flat0 = 1, flat1 = 0; // bent flat
        i64 torn0 = 1, torn1 = 0; // torn out (within the flat ones)
    };
    const i64 row0 = cz0 * k_crush_side + iz0, row1 = cz1 * k_crush_side + iz1;
    std::vector<Row> rows(static_cast<usize>(row1 - row0 + 1));
    // (Torn within the bowl where depth * (1 - e^2)^2 reaches the gone depth.)
    const double torn_within =
        dent.depth >= k_crush_gone_depth ? 1.0 - std::sqrt(static_cast<double>(k_crush_gone_depth) / dent.depth) : -1.0;
    for (i64 row = row0; row <= row1; ++row) {
        Row& r = rows[static_cast<usize>(row - row0)];
        const double tz = (static_cast<double>(row) + 0.5) * k_crush_texel - z;
        run(tz, 2.25, [&](double e2) { return bend_at(e2) > 0 || torn_at(e2); }, r.bent0, r.bent1);
        if (r.bent0 > r.bent1 || mound) continue;
        run(tz, 1.5625, [](double e2) { return e2 <= 1.5625; }, r.flat0, r.flat1);
        if (torn_within >= 0.0) run(tz, torn_within + 1e-6, torn_at, r.torn0, r.torn1);
    }
    // The tiles the dent bends something in, each with its texels' bounds: found and made here, in
    // order (a new tile may let the oldest go), then filled apart (on `jobs`, a tile each).
    struct Part {
        CrushTile* tile = nullptr;
        i64 cx = 0, cz = 0, i0 = 0, i1 = 0, j0 = 0, j1 = 0;
        bool fresh = false; // made by this press: its texels not yet there (all standing)
        bool moved = false;
    };
    std::vector<Part> parts;
    std::unordered_set<CellCoord, CellCoordHash> seen;
    usize texels = 0;
    ++m_presses;
    for (i64 cz = cz0; cz <= cz1; ++cz) {
        for (i64 cx = cx0; cx <= cx1; ++cx) {
            Part part;
            part.cx = cx;
            part.cz = cz;
            part.i0 = cx == cx0 ? ix0 : 0;
            part.i1 = cx == cx1 ? ix1 : k_crush_side - 1;
            part.j0 = cz == cz0 ? iz0 : 0;
            part.j1 = cz == cz1 ? iz1 : k_crush_side - 1;
            usize reached = 0;
            for (i64 j = part.j0; j <= part.j1; ++j) {
                const Row& r = rows[static_cast<usize>(cz * k_crush_side + j - row0)];
                const i64 f = std::max(r.bent0, cx * k_crush_side + part.i0), l = std::min(r.bent1, cx * k_crush_side + part.i1);
                if (f <= l) reached += static_cast<usize>(l - f + 1);
            }
            if (reached == 0) continue;
            texels += reached;
            part.tile = &tile({static_cast<i32>(cx), static_cast<i32>(cz)}, changed, seen, &part.fresh);
            part.tile->pressed = m_presses;
            parts.push_back(part);
        }
    }
    const u32 now_tick = now();
    const u64 tick = m_tick;
    const u32 flat = wrap(tick + k_stand_ticks);
    const auto fill = [&](Part& part) {
        CrushTile& t = *part.tile;
        if (part.fresh) t.texels.assign(k_texels, 0);
        // One texel, bent `bend` ticks and torn or not.
        const auto mark = [&](u32& texel, u32 bend, bool torn) {
            if (bend == 0 && !torn) return;
            // Ticks left until it is up as it stands (crush_bent's, kept whole).
            u32 left = 0;
            if ((texel & 0xFFFFu) != 0) {
                left = ((texel & 0xFFFFu) + k_crush_ticks - now_tick) % k_crush_ticks;
                if (left > k_stand_ticks) left = 0;
            }
            if (bend > left) {
                texel = (texel & k_gone_bit) | wrap(tick + bend);
                t.up_until = std::max(t.up_until, tick + bend);
                part.moved = true;
            }
            if (torn && (texel & k_gone_bit) == 0) {
                texel |= k_gone_bit;
                t.any_gone = true;
                part.moved = true;
            }
        };
        const i64 base = part.cx * k_crush_side;
        for (i64 j = part.j0; j <= part.j1; ++j) {
            const i64 row = part.cz * k_crush_side + j;
            const Row& r = rows[static_cast<usize>(row - row0)];
            const i64 i0 = std::max(part.i0, r.bent0 - base), i1 = std::min(part.i1, r.bent1 - base);
            if (i0 > i1) continue;
            const double tz = (static_cast<double>(row) + 0.5) * k_crush_texel - z;
            u32* texel = t.texels.data() + static_cast<usize>(j) * k_crush_side;
            const auto each = [&](i64 from, i64 to) {
                for (i64 i = from; i <= to; ++i) {
                    const double e2 = e2_at(base + i, tz);
                    mark(texel[i], bend_at(e2), torn_at(e2));
                }
            };
            // The flat ones between (none for a mound: each texel asked).
            const i64 f0 = std::max(i0, r.flat0 - base), f1 = std::min(i1, r.flat1 - base);
            if (f0 > f1) {
                each(i0, i1);
                continue;
            }
            each(i0, f0 - 1);
            each(f1 + 1, i1);
            const i64 t0 = std::max(f0, r.torn0 - base), t1 = std::min(f1, r.torn1 - base);
            if (part.fresh) {
                // All standing: one value each, no texel read.
                std::fill(texel + f0, texel + f1 + 1, flat);
                if (t0 <= t1) {
                    std::fill(texel + t0, texel + t1 + 1, flat | k_gone_bit);
                    t.any_gone = true;
                }
                t.up_until = std::max(t.up_until, tick + k_stand_ticks);
                part.moved = true;
            } else {
                for (i64 i = f0; i <= f1; ++i) mark(texel[i], k_stand_ticks, i >= t0 && i <= t1);
            }
        }
    };
    // (A footprint's few thousand texels are done before a worker wakes.)
    if (jobs != nullptr && parts.size() > 1 && texels >= 65536) {
        jobs->parallel_for(parts.size(), 1, [&](usize begin, usize end) {
            for (usize k = begin; k < end; ++k) fill(parts[k]);
        });
    } else {
        for (Part& part : parts) fill(part);
    }
    for (const Part& part : parts) {
        if (part.moved) part.tile->version = ++m_versions;
        m_bent.insert({static_cast<i32>(part.cx), static_cast<i32>(part.cz)});
    }
    // (A tile reached, nothing in it moved (bent as far already), still counts as changed: it was pressed.)
}

void CrushMap::stand(float seconds, std::vector<CellCoord>& changed) {
    if (!(seconds > 0.0f) || !std::isfinite(seconds)) return;
    m_waiting = std::min(m_waiting + seconds, 3600.0f);
    const u64 ticks = static_cast<u64>(m_waiting / k_crush_tick);
    if (ticks == 0) return;
    m_waiting -= static_cast<float>(ticks) * k_crush_tick;
    m_tick += ticks;
    // Tiles all up again: their ticks back to 0 (a wrapped clock never reads one as fresh), and
    // let go when nothing in them is gone.
    std::vector<CellCoord> up;
    for (const CellCoord cell : m_bent) {
        CrushTile& t = m_tiles.at(cell);
        if (t.up_until <= m_tick) {
            up.push_back(cell);
        } else if (m_tick - t.swept >= k_crush_sweep_ticks) {
            // Still bent in part: the texels long up set back to 0 (they read the same now).
            t.swept = m_tick;
            const u32 at = now();
            for (u32& texel : t.texels) {
                if ((texel & 0xFFFFu) != 0 && crush_bent(texel, at) == 0.0f) texel &= k_gone_bit;
            }
        }
    }
    for (const CellCoord cell : up) {
        m_bent.erase(cell);
        changed.push_back(cell);
        CrushTile& t = m_tiles.at(cell);
        if (!t.any_gone) {
            m_tiles.erase(cell);
            continue;
        }
        for (u32& texel : t.texels) texel &= k_gone_bit;
        t.swept = m_tick;
        t.version = ++m_versions;
    }
}

const CrushTile* CrushMap::find(CellCoord cell) const {
    const auto it = m_tiles.find(cell);
    return it == m_tiles.end() ? nullptr : &it->second;
}

float CrushMap::bent_at(double x, double z) const {
    i64 cx = 0, i = 0, cz = 0, j = 0;
    texel_of(x, cx, i);
    texel_of(z, cz, j);
    if (!in_i32(cx) || !in_i32(cz)) return 0.0f;
    const CrushTile* t = find({static_cast<i32>(cx), static_cast<i32>(cz)});
    return t == nullptr ? 0.0f : crush_bent(t->texels[static_cast<usize>(j) * k_crush_side + static_cast<usize>(i)], now());
}

bool CrushMap::gone_at(double x, double z) const {
    i64 cx = 0, i = 0, cz = 0, j = 0;
    texel_of(x, cx, i);
    texel_of(z, cz, j);
    if (!in_i32(cx) || !in_i32(cz)) return false;
    const CrushTile* t = find({static_cast<i32>(cx), static_cast<i32>(cz)});
    return t != nullptr && (t->texels[static_cast<usize>(j) * k_crush_side + static_cast<usize>(i)] & k_gone_bit) != 0;
}

void CrushMap::clear(std::vector<CellCoord>& changed) {
    for (const auto& [cell, t] : m_tiles) changed.push_back(cell);
    m_tiles.clear();
    m_bent.clear();
}

} // namespace giant::world
